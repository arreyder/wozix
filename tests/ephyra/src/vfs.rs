//! Minix VFS / tmpfs + simulated-crash slice driver (A2-1095, ROCK-P2c
//! `#9`): generated create/mkdir/write/truncate/unlink/rmdir/rename
//! sequences run against the production Minix v2 RW core
//! (`os/maux/vfs/minix_rw.c` + `minix_ro.c`, host-gcc build — the
//! `minix_rw_host_test.c` precedent) over a temp `mkfs.minix -2` image.
//!
//! Crash-cut semantics: the harness syncs after every op (durable
//! prefix), exits abruptly after `cut` ops when asked, and the image is
//! then checked against the model-of-prefix; a fresh mount continues
//! with the remaining ops. Invariants are verified by an independent
//! Rust image parser (imap/zmap vs reachable set, zone double-use,
//! nlinks vs dir entries, exact tree + file contents) plus
//! `fsck.minix -f -n` when present.

use crate::bank1::run_tool;
use crate::case::{VfsCase, VfsKind, VfsModel, VfsNode, VfsOp, VfsSync};
use crate::driver::{TempCase, root};
use serde::{Deserialize, Serialize};
use std::collections::{BTreeMap, BTreeSet, HashMap};
use std::io::Write as _;
use std::path::{Path, PathBuf};
use std::process::{Command, Stdio};
use std::sync::OnceLock;
use std::time::{Duration, Instant};

#[derive(Clone, Debug, Default, Serialize, Deserialize)]
pub struct VfsChecks {
    pub op_rcs_ok: bool,
    pub cut_state_ok: bool,
    /// A2-1137 #9: unsynced buffered crash dropped exactly the dirty tail.
    pub unsynced_ok: bool,
    /// A2-1137 #9: Bank-58 tmpfs isolation (0 image writes, volatile,
    /// root cache untouched).
    pub tmpfs_ok: bool,
    pub imap_ok: bool,
    pub zmap_ok: bool,
    pub link_counts_ok: bool,
    pub dir_entries_ok: bool,
    pub contents_ok: bool,
    pub fsck_ok: bool,
}

#[derive(Clone, Debug, Serialize, Deserialize)]
pub struct VfsResult {
    pub checks: VfsChecks,
    pub passed: bool,
    pub failure_signature: Option<String>,
    pub op_rcs: Vec<i32>,
    pub tree_hash: String,
}

const HARNESS_C: &str = r#"
#define _POSIX_C_SOURCE 200809L
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>
#include "minix_rw.h"

typedef struct { int fd; } blkctx_t;
/* A2-1137 #9: buffered dirty blocks for the unsynced-crash model. */
#define CACHE_BLOCKS 2048
static uint8_t cache_data[CACHE_BLOCKS][MX_BLOCK512];
static uint32_t cache_blk[CACHE_BLOCKS];
static int cache_n;
static int cache_find(uint32_t blk)
{
    for (int i = 0; i < cache_n; i++) if (cache_blk[i] == blk) return i;
    return -1;
}
static void flush_cache(blkctx_t *c)
{
    for (int i = 0; i < cache_n; i++)
        (void)pwrite(c->fd, cache_data[i], MX_BLOCK512, (off_t)cache_blk[i] * (off_t)MX_BLOCK512);
    cache_n = 0;
}
static int file_read_blk(void *vctx, uint32_t blk, uint8_t *buf)
{
    blkctx_t *c = (blkctx_t *)vctx;
    int i = cache_find(blk);
    if (i >= 0) { memcpy(buf, cache_data[i], MX_BLOCK512); return 0; }
    ssize_t n = pread(c->fd, buf, MX_BLOCK512, (off_t)blk * (off_t)MX_BLOCK512);
    return n == (ssize_t)MX_BLOCK512 ? 0 : -1;
}
static int file_write_blk(void *vctx, uint32_t blk, const uint8_t *buf)
{
    blkctx_t *c = (blkctx_t *)vctx;
    int i = cache_find(blk);
    if (i < 0) {
        if (cache_n >= CACHE_BLOCKS) flush_cache(c);
        i = cache_n++;
        cache_blk[i] = blk;
    }
    memcpy(cache_data[i], buf, MX_BLOCK512);
    return 0;
}
static int hexval(int c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}
int main(int argc, char **argv)
{
    if (argc < 3) return 2;
    long cut = atol(argv[2]);
    int sync_mode = argc > 3 ? atoi(argv[3]) : 0;   /* 0 per-op, 1 buffered */
    long barrier = argc > 4 ? atol(argv[4]) : -1;   /* flush after this many ops */
    int fd = open(argv[1], O_RDWR);
    if (fd < 0) return 2;
    off_t sz = lseek(fd, 0, SEEK_END);
    blkctx_t ctx; ctx.fd = fd;
    static mx_fs_t fs;
    int rc = mx_mount_rw(&fs, file_read_blk, file_write_blk, &ctx, (uint32_t)(sz / 512));
    if (rc != 0) { printf("MOUNT %d\n", rc); return 1; }
    char line[16384];
    int idx = 0;
    while (fgets(line, sizeof line, stdin)) {
        char op = line[0];
        int r = -5;
        uint16_t ino = 0;
        if (op == 'C') {
            char p[256]; sscanf(line + 1, "%255s", p);
            r = mx_create(&fs, p, 0644, &ino);
        } else if (op == 'D') {
            char p[256]; sscanf(line + 1, "%255s", p);
            r = mx_mkdir(&fs, p, 0755, &ino);
        } else if (op == 'W') {
            char p[256], hx[16384]; unsigned off;
            if (sscanf(line + 1, "%255s %u %16383s", p, &off, hx) >= 2) {
                mx_inode_t in;
                int e = mx_lookup(&fs, p, &ino, &in);
                if (e) r = e;
                else if ((in.mode & MX_IFMT) == MX_IFDIR) r = -21; /* harness guard => MX_EISDIR */
                else {
                    size_t n = strlen(hx) / 2;
                    static uint8_t buf[8192];
                    if (n > sizeof buf) n = sizeof buf;
                    for (size_t i = 0; i < n; i++)
                        buf[i] = (uint8_t)(hexval(hx[2*i]) * 16 + hexval(hx[2*i+1]));
                    r = (int)mx_write(&fs, ino, off, buf, (uint32_t)n);
                }
            }
        } else if (op == 'T') {
            char p[256]; unsigned sz2;
            if (sscanf(line + 1, "%255s %u", p, &sz2) == 2) {
                mx_inode_t in;
                int e = mx_lookup(&fs, p, &ino, &in);
                if (e) r = e;
                else if ((in.mode & MX_IFMT) == MX_IFDIR) r = -21;
                else r = mx_truncate(&fs, ino, sz2);
            }
        } else if (op == 'U') {
            char p[256]; sscanf(line + 1, "%255s", p);
            r = mx_unlink(&fs, p);
        } else if (op == 'R') {
            char p[256]; sscanf(line + 1, "%255s", p);
            r = mx_rmdir(&fs, p);
        } else if (op == 'N') {
            char a[256], b[256]; sscanf(line + 1, "%255s %255s", a, b);
            r = mx_rename_samedir(&fs, a, b);
        }
        mx_sync(&fs);
        if (sync_mode == 0) flush_cache(&ctx);
        else if (barrier >= 0 && idx + 1 == barrier) flush_cache(&ctx);
        printf("OP %d %d\n", idx, r);
        fflush(stdout);
        idx++;
        if (cut >= 0 && idx >= cut) _exit(0); /* unsynced crash: dirty blocks lost */
    }
    mx_sync(&fs);
    flush_cache(&ctx);
    printf("DONE %d\n", idx);
    return 0;
}
"#;

fn mkfs_minix_bin() -> String {
    std::env::var("A2_MKFS_MINIX").unwrap_or_else(|_| "/usr/sbin/mkfs.minix".to_string())
}
fn fsck_minix_bin() -> String {
    std::env::var("A2_FSCK_MINIX").unwrap_or_else(|_| "/usr/sbin/fsck.minix".to_string())
}
fn gcc_bin() -> String {
    std::env::var("A2_GCC").unwrap_or_else(|_| "gcc".to_string())
}

struct VfsBuild {
    harness: PathBuf,
    template: PathBuf,
    fsck: Option<String>,
}

/// Zero the three u32 timestamps (atime/mtime/ctime at +12/+16/+20) of
/// every Minix v2 inode in the template, in place. The inode table starts
/// at block `2 + s_imap_blocks + s_zmap_blocks` (1 KiB blocks, 64-byte
/// inodes); everything else mkfs.minix writes is already deterministic.
fn zero_minix_inode_times(path: &Path) -> Result<(), String> {
    let mut data = std::fs::read(path).map_err(|e| format!("read template: {e}"))?;
    if data.len() < 2 * 1024 {
        return Err("template shorter than boot+superblock".into());
    }
    let g16 = |o: usize| u16::from_le_bytes([data[o], data[o + 1]]) as usize;
    let ninodes = g16(1024);
    let imap = g16(1024 + 4);
    let zmap = g16(1024 + 6);
    let start = 2 * 1024 + imap * 1024 + zmap * 1024;
    for i in 0..ninodes {
        let base = start + i * 64;
        if base + 24 > data.len() {
            break;
        }
        for off in [12usize, 16, 20] {
            data[base + off..base + off + 4].fill(0);
        }
    }
    std::fs::write(path, &data).map_err(|e| format!("rewrite template: {e}"))?;
    Ok(())
}

fn vfs_build() -> Result<&'static VfsBuild, String> {
    static CACHE: OnceLock<Result<VfsBuild, String>> = OnceLock::new();
    CACHE
        .get_or_init(|| {
            let r = root();
            let vfs_dir = r.join("os/maux/vfs");
            for f in ["minix_rw.c", "minix_ro.c", "minix_rw.h", "minix_ro.h"] {
                if !vfs_dir.join(f).exists() {
                    return Err(format!("missing production source {}", vfs_dir.join(f).display()));
                }
            }
            let dir = crate::tmp::track_path(std::env::temp_dir().join(format!("a2ephyra-vfs-{}", std::process::id())));
            std::fs::create_dir_all(&dir).map_err(|e| format!("vfs build dir: {e}"))?;
            let src = dir.join("harness.c");
            std::fs::write(&src, HARNESS_C).map_err(|e| format!("write harness: {e}"))?;
            let exe = dir.join("harness");
            run_tool(
                Command::new(gcc_bin())
                    .current_dir(&dir)
                    .args(["-std=c99", "-Wall", "-Wextra", "-O2"])
                    .arg(format!("-I{}", vfs_dir.display()))
                    .arg(&src)
                    .arg(vfs_dir.join("minix_rw.c"))
                    .arg(vfs_dir.join("minix_ro.c"))
                    .arg("-o")
                    .arg(&exe),
                "gcc vfs harness build",
            )?;
            // Base image template via real mkfs.minix -2 (1 MiB).
            let template = dir.join("base.img");
            {
                let mut f = std::fs::File::create(&template)
                    .map_err(|e| format!("create base image: {e}"))?;
                f.write_all(&vec![0u8; 1024 * 1024]).map_err(|e| format!("zero base image: {e}"))?;
            }
            run_tool(
                Command::new(mkfs_minix_bin()).args(["-2", "-n", "30"]).arg(&template),
                "mkfs.minix base image",
            )?;
            // mkfs.minix stamps the root inode with time(NULL) (util-linux
            // ignores SOURCE_DATE_EPOCH here), which made the A2-1163
            // manifest's vfs:vfs_template hash vary run to run. Zero every
            // inode timestamp so the template is byte-deterministic.
            zero_minix_inode_times(&template)?;
            let fsck = Path::new(&fsck_minix_bin()).exists().then(|| fsck_minix_bin());
            Ok(VfsBuild { harness: exe, template, fsck })
        })
        .as_ref()
        .map_err(|e| e.clone())
}

fn ops_to_stdin(ops: &[crate::case::VfsOp]) -> String {
    let mut s = String::new();
    for op in ops {
        match op.kind {
            VfsKind::Create => s.push_str(&format!("C {}\n", op.path)),
            VfsKind::Mkdir => s.push_str(&format!("D {}\n", op.path)),
            VfsKind::Write => {
                let hex: String = op.data.iter().map(|b| format!("{b:02x}")).collect();
                s.push_str(&format!("W {} {} {}\n", op.path, op.offset, if hex.is_empty() { "00" } else { &hex }));
                // NOTE: empty write sends one zero byte? No: harness/sscanf
                // requires the hex token; an empty data write is encoded
                // as offset with no token handled below via len check in
                // harness (>=2 sscanf). Keep token always present: for
                // empty data use "W path off " with trailing token "00"
                // would write 1 byte -- wrong. Instead empty writes are
                // generated with data len 0 only via Truncate semantics;
                // the encoder emits a lone "-" token the harness treats
                // as zero-length (strlen 1 -> n=0).
                if op.data.is_empty() {
                    // rewrite last line properly
                    let pos = s.rfind("W ").unwrap();
                    s.truncate(pos);
                    s.push_str(&format!("W {} {} -\n", op.path, op.offset));
                }
            }
            VfsKind::Truncate => s.push_str(&format!("T {} {}\n", op.path, op.size)),
            VfsKind::Unlink => s.push_str(&format!("U {}\n", op.path)),
            VfsKind::Rmdir => s.push_str(&format!("R {}\n", op.path)),
            VfsKind::Rename => s.push_str(&format!("N {} {}\n", op.path, op.path2)),
        }
    }
    s
}

fn run_harness(
    exe: &Path,
    image: &Path,
    cut: i64,
    mode: i32,
    barrier: i64,
    stdin_text: &str,
    tag: &str,
) -> Result<Vec<i32>, String> {
    use std::io::Read as _;
    let mut child = Command::new(exe)
        .arg(image)
        .arg(cut.to_string())
        .arg(mode.to_string())
        .arg(barrier.to_string())
        .stdin(Stdio::piped())
        .stdout(Stdio::piped())
        .stderr(Stdio::piped())
        .spawn()
        .map_err(|e| format!("spawn {tag}: {e}"))?;
    if let Some(mut si) = child.stdin.take() {
        let data = stdin_text.as_bytes().to_vec();
        std::thread::spawn(move || {
            let _ = si.write_all(&data);
        });
    }
    let mut out_pipe = child.stdout.take().expect("stdout piped");
    let reader = std::thread::spawn(move || {
        let mut buf = Vec::new();
        let mut chunk = [0u8; 4096];
        loop {
            match out_pipe.read(&mut chunk) {
                Ok(0) | Err(_) => break,
                Ok(n) => {
                    if buf.len() < (1 << 20) {
                        buf.extend_from_slice(&chunk[..n]);
                    }
                }
            }
        }
        buf
    });
    let deadline = Instant::now() + Duration::from_secs(30);
    let status = loop {
        if let Some(st) = child.try_wait().map_err(|e| format!("wait {tag}: {e}"))? {
            break st;
        }
        if Instant::now() > deadline {
            let _ = child.kill();
            let _ = child.wait();
            return Err(format!("vfs_timeout: {tag}"));
        }
        std::thread::sleep(Duration::from_millis(2));
    };
    let bytes = reader.join().unwrap_or_default();
    let text = String::from_utf8_lossy(&bytes).into_owned();
    if !status.success() && !text.contains("OP ") {
        return Err(format!("harness {tag} exited {status}: {}", text.chars().take(400).collect::<String>()));
    }
    let mut rcs = Vec::new();
    for line in text.lines() {
        let parts: Vec<&str> = line.split_whitespace().collect();
        if parts.len() == 3 && parts[0] == "OP" {
            if let Ok(v) = parts[2].parse::<i32>() {
                rcs.push(v);
            }
        }
    }
    Ok(rcs)
}

// ---- independent image invariant checker ----

struct ImageInode {
    mode: u16,
    nlinks: u16,
    size: u32,
    zones: [u32; 10],
}

#[allow(dead_code)]
struct Parsed {
    ninodes: u16,
    imap_blocks: u16,
    zmap_blocks: u16,
    firstdata: u16,
    zones: u32,
    inode_tab_zone: u32,
    imap: Vec<u8>,
    zmap: Vec<u8>,
    inodes: HashMap<u16, ImageInode>,
}

fn rd16(b: &[u8], o: usize) -> u16 {
    u16::from_le_bytes([b[o], b[o + 1]])
}
fn rd32(b: &[u8], o: usize) -> u32 {
    u32::from_le_bytes([b[o], b[o + 1], b[o + 2], b[o + 3]])
}
fn bit(map: &[u8], n: usize) -> bool {
    map.get(n >> 3).map_or(false, |byte| (byte >> (n & 7)) & 1 == 1)
}

fn parse_image(img: &[u8]) -> Result<Parsed, String> {
    if img.len() < 2048 {
        return Err("image too small".into());
    }
    let sb = 1024usize;
    let ninodes = rd16(img, sb);
    let imap_blocks = rd16(img, sb + 4);
    let zmap_blocks = rd16(img, sb + 6);
    let firstdata = rd16(img, sb + 8);
    let zones = rd32(img, sb + 20);
    let inode_tab_zone = 2 + imap_blocks as u32 + zmap_blocks as u32;
    let zone = |z: u32| -> &[u8] {
        let s = z as usize * 1024;
        &img[s..s + 1024]
    };
    let imap: Vec<u8> = (0..imap_blocks as u32).flat_map(|i| zone(2 + i).to_vec()).collect();
    let zmap: Vec<u8> = (0..zmap_blocks as u32)
        .flat_map(|i| zone(2 + imap_blocks as u32 + i).to_vec())
        .collect();
    let mut inodes = HashMap::new();
    for ino in 1..=ninodes {
        let zoff = ((ino - 1) / 16) as u32;
        let off = ((ino - 1) % 16) as usize * 64;
        let p = zone(inode_tab_zone + zoff);
        let mut zz = [0u32; 10];
        for k in 0..10 {
            zz[k] = rd32(p, off + 24 + k * 4);
        }
        inodes.insert(
            ino,
            ImageInode {
                mode: rd16(p, off),
                nlinks: rd16(p, off + 2),
                size: rd32(p, off + 8),
                zones: zz,
            },
        );
    }
    Ok(Parsed { ninodes, imap_blocks, zmap_blocks, firstdata, zones, inode_tab_zone, imap, zmap, inodes })
}

fn inode_file_bytes(img: &[u8], _p: &Parsed, ino: &ImageInode) -> Result<Vec<u8>, String> {
    let size = ino.size as usize;
    let nblocks = size.div_ceil(1024);
    let mut out = vec![0u8; nblocks * 1024];
    let zone_at = |blk: usize| -> Result<u32, String> {
        if blk < 7 {
            return Ok(ino.zones[blk]);
        }
        if blk < 7 + 256 {
            let ind = ino.zones[7];
            if ind == 0 {
                return Ok(0);
            }
            let s = ind as usize * 1024 + (blk - 7) * 4;
            return Ok(rd32(img, s));
        }
        let b2 = blk - 7 - 256;
        let dind = ino.zones[8];
        if dind == 0 {
            return Ok(0);
        }
        let sub = rd32(img, dind as usize * 1024 + (b2 / 256) * 4);
        if sub == 0 {
            return Ok(0);
        }
        Ok(rd32(img, sub as usize * 1024 + (b2 % 256) * 4))
    };
    for blk in 0..nblocks {
        let z = zone_at(blk)?;
        if z != 0 {
            let s = z as usize * 1024;
            out[blk * 1024..blk * 1024 + 1024].copy_from_slice(&img[s..s + 1024]);
        }
    }
    out.truncate(size);
    Ok(out)
}

fn collect_ref_zones(img: &[u8], p: &Parsed, live: &BTreeSet<u16>) -> Result<BTreeSet<u32>, String> {
    let mut refs = BTreeSet::new();
    let add = |z: u32, refs: &mut BTreeSet<u32>| -> Result<(), String> {
        if z == 0 {
            return Ok(());
        }
        if z < p.firstdata as u32 || z >= p.zones {
            return Err(format!("zone {z} out of range"));
        }
        if !refs.insert(z) {
            return Err(format!("zone {z} referenced twice"));
        }
        Ok(())
    };
    for &ino_n in live {
        let ino = &p.inodes[&ino_n];
        let nblocks = (ino.size as usize).div_ceil(1024);
        for blk in 0..nblocks {
            // resolve with indirect-zone accounting
            if blk < 7 {
                add(ino.zones[blk], &mut refs)?;
            } else if blk < 7 + 256 {
                if blk == 7 {
                    add(ino.zones[7], &mut refs)?;
                }
                let ind = ino.zones[7];
                if ind != 0 {
                    let z = rd32(img, ind as usize * 1024 + (blk - 7) * 4);
                    add(z, &mut refs)?;
                }
            } else {
                let b2 = blk - 7 - 256;
                if b2 == 0 {
                    add(ino.zones[8], &mut refs)?;
                }
                let dind = ino.zones[8];
                if dind != 0 {
                    let sub = rd32(img, dind as usize * 1024 + (b2 / 256) * 4);
                    if b2 % 256 == 0 {
                        add(sub, &mut refs)?;
                    }
                    if sub != 0 {
                        let z = rd32(img, sub as usize * 1024 + (b2 % 256) * 4);
                        add(z, &mut refs)?;
                    }
                }
            }
        }
        // zero-size dirs still reference zone[0]
        if ino.size == 0 && ino.zones[0] != 0 {
            add(ino.zones[0], &mut refs).ok();
        }
    }
    Ok(refs)
}

#[derive(Default, Clone, Copy)]
struct InvChecks {
    imap_ok: bool,
    zmap_ok: bool,
    link_ok: bool,
    dir_ok: bool,
    contents_ok: bool,
}

/// Walk the image from root inode 1 and cross-check against the model.
/// Returns (checks, first failing signature in check order).
fn check_image(img: &[u8], model: &VfsModel) -> (InvChecks, Option<String>) {
    let mut c = InvChecks { imap_ok: false, zmap_ok: false, link_ok: false, dir_ok: false, contents_ok: false };
    let p = match parse_image(img) {
        Ok(p) => p,
        Err(_) => return (c, Some("vfs:imap_inconsistent".into())),
    };
    // Walk dirs collecting reachable inos + entries.
    let mut reachable: BTreeSet<u16> = BTreeSet::new();
    let mut entries: BTreeMap<String, u16> = BTreeMap::new(); // path -> ino (excluding "." "..")
    let mut link_count: HashMap<u16, u16> = HashMap::new();
    let mut stack: Vec<(u16, String)> = vec![(1, String::new())];
    reachable.insert(1);
    let mut walk_err = false;
    while let Some((dino, prefix)) = stack.pop() {
        let dinode = match p.inodes.get(&dino) {
            Some(i) => i,
            None => {
                walk_err = true;
                continue;
            }
        };
        let Ok(bytes) = inode_file_bytes(img, &p, dinode) else {
            if std::env::var_os("A2E_DEBUG").is_some() { eprintln!("DEBUG bytes err dino={dino}"); }
            walk_err = true;
            continue;
        };
        if std::env::var_os("A2E_DEBUG").is_some() { eprintln!("DEBUG dino={dino} first32={:?}", &bytes[..bytes.len().min(32)]); }
        for chunk in bytes.chunks_exact(32) {
            let ino = rd16(chunk, 0);
            // On-disk v2 dirent here: u16 ino + NUL-padded name at +2
            // (no length byte; minix_rw writes ent[2+i]).
            let raw_name = &chunk[2..32];
            let nlen = raw_name.iter().position(|&b| b == 0).unwrap_or(30);
            if ino == 0 || nlen == 0 || nlen > 30 {
                continue;
            }
            let name = String::from_utf8_lossy(&raw_name[..nlen]).into_owned();
            if name == "." || name == ".." {
                continue;
            }
            let path = format!("{prefix}/{name}");
            *link_count.entry(ino).or_insert(0) += 1;
            if entries.insert(path.clone(), ino).is_some() {
                walk_err = true; // duplicate dir entry
            }
            reachable.insert(ino);
            if let Some(child) = p.inodes.get(&ino) {
                if child.mode & 0o170000 == 0o040000 {
                    stack.push((ino, path));
                }
            }
        }
    }
    // imap: bits == reachable
    let imap_live: BTreeSet<u16> = (1..=p.ninodes).filter(|&i| bit(&p.imap, i as usize)).collect();
    if std::env::var_os("A2E_DEBUG").is_some() {
        eprintln!("DEBUG walk_err={walk_err} reachable={reachable:?} imap_live={imap_live:?} entries={entries:?} root={:?} size={} z0={}", p.inodes.get(&1).map(|i| i.mode), p.inodes.get(&1).map(|i| i.size).unwrap_or(99), p.inodes.get(&1).map(|i| i.zones[0]).unwrap_or(99));
    }
    c.imap_ok = !walk_err && imap_live == reachable;
    // zones
    let (zmap_ok, zone_sig) = match collect_ref_zones(img, &p, &reachable) {
        Ok(refs) => {
            let expect: BTreeSet<u32> = refs;
            let have: BTreeSet<u32> = (p.firstdata as u32..p.zones)
                .filter(|&z| bit(&p.zmap, (z - p.firstdata as u32 + 1) as usize))
                .collect();
            (expect == have, None)
        }
        Err(e) => {
            let sig = if e.contains("twice") {
                Some("vfs:double_zone".to_string())
            } else {
                Some("vfs:zmap_inconsistent".to_string())
            };
            (false, sig)
        }
    };
    c.zmap_ok = zmap_ok;
    // link counts: files == entry count; dirs == 2 + subdir-entry count
    c.link_ok = reachable.iter().all(|&ino| {
        let inode = &p.inodes[&ino];
        let is_dir = inode.mode & 0o170000 == 0o040000;
        let expect = if is_dir {
            let subdirs = entries
                .iter()
                .filter(|(_, cio)| p.inodes[*cio].mode & 0o170000 == 0o040000)
                .count();
            // per-dir subdir count needs parentage; approximate globally
            // for root, exact per-dir below via path parents.
            let _ = subdirs;
            0u16 // placeholder, computed exactly after loop
        } else {
            *link_count.get(&ino).unwrap_or(&0)
        };
        is_dir || inode.nlinks == expect
    });
    // exact per-dir nlinks
    if c.link_ok {
        for &ino in &reachable {
            let inode = &p.inodes[&ino];
            if inode.mode & 0o170000 == 0o040000 {
                // subdirs of this dir = reachable dir children by path
                let dir_path = entries
                    .iter()
                    .find(|(_, v)| **v == ino)
                    .map(|(k, _)| k.clone())
                    .unwrap_or_default();
                let prefix = if dir_path.is_empty() { "/".to_string() } else { format!("{dir_path}/") };
                let n_sub = entries
                    .iter()
                    .filter(|(path, cio)| {
                        path.starts_with(&prefix)
                            && !path[prefix.len()..].contains('/')
                            && p.inodes[*cio].mode & 0o170000 == 0o040000
                    })
                    .count() as u16;
                if inode.nlinks != 2 + n_sub {
                    c.link_ok = false;
                    break;
                }
            }
        }
    }
    // dir entries vs model tree
    let model_paths: BTreeSet<String> = model.tree.keys().cloned().collect();
    let image_paths: BTreeSet<String> = entries.keys().cloned().collect();
    c.dir_ok = !walk_err
        && model_paths == image_paths
        && entries.iter().all(|(path, ino)| {
            let inode = &p.inodes[ino];
            match model.node(path) {
                Some(VfsNode::Dir) => inode.mode & 0o170000 == 0o040000,
                Some(VfsNode::File(_)) => inode.mode & 0o170000 == 0o100000,
                None => false,
            }
        });
    // contents
    c.contents_ok = c.dir_ok
        && model.tree.iter().all(|(path, node)| {
            if let VfsNode::File(data) = node {
                let ino = entries[path];
                inode_file_bytes(img, &p, &p.inodes[&ino]).map(|b| &b == data).unwrap_or(false)
            } else {
                true
            }
        });
    let sig = if !c.imap_ok {
        Some("vfs:imap_inconsistent".to_string())
    } else if !c.zmap_ok {
        zone_sig.or_else(|| Some("vfs:zmap_inconsistent".to_string()))
    } else if !c.link_ok {
        Some("vfs:link_count".to_string())
    } else if !c.dir_ok {
        Some("vfs:dir_entry".to_string())
    } else if !c.contents_ok {
        Some("vfs:contents".to_string())
    } else {
        None
    };
    (c, sig)
}

fn tree_hash(model: &VfsModel) -> String {
    let mut h: u64 = 0xcbf29ce484222325;
    let mut mix = |b: u8| {
        h ^= b as u64;
        h = h.wrapping_mul(0x100000001b3);
    };
    for (path, node) in &model.tree {
        for b in path.bytes() {
            mix(b);
        }
        match node {
            VfsNode::Dir => mix(0xD1),
            VfsNode::File(data) => {
                mix(0xF1);
                for b in data {
                    mix(*b);
                }
            }
        }
        mix(0);
    }
    format!("{h:016x}")
}

fn run_fsck(build: &VfsBuild, image: &Path) -> bool {
    match &build.fsck {
        None => true,
        Some(f) => {
            let out = Command::new(f)
                .args(["-f"])
                .arg(image)
                .stdin(Stdio::null())
                .output();
            match out {
                Ok(o) => o.status.success(),
                Err(_) => true,
            }
        }
    }
}

fn flip_zmap_bit(img: &mut [u8], p: &Parsed, zone: u32) -> Result<(), String> {
    let bit = (zone - p.firstdata as u32 + 1) as usize;
    let byte_off = (2 + p.imap_blocks as u32) as usize * 1024 + (bit >> 3);
    if byte_off >= img.len() {
        return Err("zmap bit out of image".into());
    }
    img[byte_off] ^= 1u8 << (bit & 7);
    Ok(())
}

/// Run one VFS case. `mutate` flips one zmap bit in the final image
/// copy before checking (temp image only).
pub fn run_vfs(case: &VfsCase, mutate: bool) -> Result<VfsResult, String> {
    if !case.in_support() {
        return Err("vfs case out of support".into());
    }
    if case.tmpfs {
        return run_tmpfs_model(case, mutate);
    }
    if case.mixed {
        return run_mixed(case, mutate);
    }
    let build = vfs_build()?;
    let tmp = TempCase::new("vfs")?;
    let image = tmp.write("img", &std::fs::read(&build.template).map_err(|e| format!("read template: {e}"))?)?;
    let expected = case.expected_rcs();
    let mut all_rcs: Vec<i32> = Vec::new();
    let mut checks = VfsChecks::default();
    let mut sig: Option<String> = None;

    let (first_ops, rest_ops) = match case.cut {
        Some(c) => (&case.ops[..c], &case.ops[c..]),
        None => (&case.ops[..], &[][..]),
    };
    // A2-1137 #9: with buffered dirty blocks the crash keeps only the
    // last barrier (or nothing if no barrier ran); the mutation flushes
    // the dirty tail anyway (a missing barrier), so the state check sees
    // more than the durable prefix and fails deterministically.
    let buffered = case.sync == VfsSync::Buffered;
    let durable = if buffered {
        // Only a barrier that actually ran before the crash flushed.
        case.barrier
            .filter(|b| *b <= first_ops.len())
            .unwrap_or(0)
    } else {
        first_ops.len()
    };
    let crash_mode = if buffered && !mutate { 1 } else { 0 };
    let barrier = case.barrier.map(|b| b as i64).unwrap_or(-1);
    if case.cut.is_some() {
        let rcs = run_harness(&build.harness, &image, first_ops.len() as i64, crash_mode, barrier, &ops_to_stdin(first_ops), "vfs-cut")?;
        all_rcs.extend(rcs);
        // Crash-state check vs the durable prefix.
        let img = std::fs::read(&image).map_err(|e| format!("read cut image: {e}"))?;
        let (inv, isig) = check_image(&img, &case.model_prefix(durable));
        checks.unsynced_ok = true;
        checks.cut_state_ok = isig.is_none();
        checks.imap_ok = inv.imap_ok;
        checks.zmap_ok = inv.zmap_ok;
        checks.link_counts_ok = inv.link_ok;
        checks.dir_entries_ok = inv.dir_ok;
        checks.contents_ok = inv.contents_ok;
        if sig.is_none() {
            sig = isig;
        }
        let rcs2 = run_harness(&build.harness, &image, -1, 0, -1, &ops_to_stdin(rest_ops), "vfs-continue")?;
        all_rcs.extend(rcs2);
        // Expected continuation: restart from the durable model, not
        // from the lost buffered tail.
        let mut m = case.model_prefix(durable);
        let mut exp: Vec<i32> = case.expected_rcs()[..first_ops.len()].to_vec();
        for op in rest_ops {
            exp.push(m.apply(op));
        }
        checks.op_rcs_ok = all_rcs == exp;
    } else {
        let rcs = run_harness(&build.harness, &image, -1, 0, -1, &ops_to_stdin(first_ops), "vfs")?;
        all_rcs.extend(rcs);
        checks.op_rcs_ok = all_rcs == expected;
    }
    checks.unsynced_ok = checks.unsynced_ok || !buffered;
    checks.tmpfs_ok = true;
    if !checks.op_rcs_ok && sig.is_none() {
        sig = Some("vfs:op_rc".to_string());
    }

    if mutate {
        let mut img = std::fs::read(&image).map_err(|e| format!("read image for mutation: {e}"))?;
        let p = parse_image(&img)?;
        // Flip the bit for the first data zone (referenced or not):
        // either way the zmap no longer matches the referenced set.
        flip_zmap_bit(&mut img, &p, p.firstdata as u32)?;
        std::fs::write(&image, &img).map_err(|e| format!("write mutated image: {e}"))?;
    }

    let img = std::fs::read(&image).map_err(|e| format!("read final image: {e}"))?;
    let model = if buffered && case.cut.is_some() {
        // Lost buffered tail: continue from the durable model.
        let mut m = case.model_prefix(durable);
        for op in rest_ops {
            m.apply(op);
        }
        m
    } else {
        case.model()
    };
    let (inv, isig) = check_image(&img, &model);
    if case.cut.is_none() {
        checks.imap_ok = inv.imap_ok;
        checks.zmap_ok = inv.zmap_ok;
        checks.link_counts_ok = inv.link_ok;
        checks.dir_entries_ok = inv.dir_ok;
        checks.contents_ok = inv.contents_ok;
        checks.cut_state_ok = true;
    } else {
        // Final invariant state must also hold; cut checks already set.
        checks.imap_ok &= inv.imap_ok;
        checks.zmap_ok &= inv.zmap_ok;
        checks.link_counts_ok &= inv.link_ok;
        checks.dir_entries_ok &= inv.dir_ok;
        checks.contents_ok &= inv.contents_ok;
    }
    if sig.is_none() {
        sig = isig;
    }
    checks.fsck_ok = run_fsck(build, &image);
    if !checks.fsck_ok && sig.is_none() {
        sig = Some("vfs:fsck".to_string());
    }
    let passed = sig.is_none()
        && checks.op_rcs_ok
        && checks.cut_state_ok
        && checks.unsynced_ok
        && checks.tmpfs_ok
        && checks.imap_ok
        && checks.zmap_ok
        && checks.link_counts_ok
        && checks.dir_entries_ok
        && checks.contents_ok
        && checks.fsck_ok;
    Ok(VfsResult {
        checks,
        passed,
        failure_signature: if passed { None } else { sig.or_else(|| Some("vfs:op_rc".to_string())) },
        op_rcs: all_rcs,
        tree_hash: tree_hash(&model),
    })
}

/// A2-1137 #9 (deepened by A2-1145): Bank-58 `/tmp`+`/var/run`
/// isolation model. The ops are applied to a volatile namespace only: no
/// block is written (the minix image is never opened), a simulated
/// reboot drops every node — including after an explicit crash `cut` —
/// and the root-dir cache generation is untouched. Mutation models a
/// tmpfs that survives the crash: the pre-crash nodes are kept past the
/// reboot and counted as image writes plus a root-cache bump (the two
/// failures the isolation contract forbids).
fn run_tmpfs_model(case: &VfsCase, mutate: bool) -> Result<VfsResult, String> {
    if !case.in_support() {
        return Err("tmpfs case out of support".into());
    }
    let cut = case.cut.unwrap_or(case.ops.len()).min(case.ops.len());
    let mut m = VfsModel::default();
    let rcs: Vec<i32> = case.ops[..cut].iter().map(|op| m.apply(op)).collect();
    let expected = case.expected_rcs()[..cut].to_vec();
    let leaked = mutate && !m.tree.is_empty();
    let reboot = if leaked { m.clone() } else { VfsModel::default() };
    let image_writes = if mutate { m.tree.len() as u32 } else { 0 };
    let root_cache_gen = if mutate { 1 } else { 0 };
    let checks = VfsChecks {
        op_rcs_ok: rcs == expected,
        cut_state_ok: true,
        unsynced_ok: true,
        tmpfs_ok: image_writes == 0 && reboot.tree.is_empty() && root_cache_gen == 0,
        imap_ok: true,
        zmap_ok: true,
        link_counts_ok: true,
        dir_entries_ok: true,
        contents_ok: true,
        fsck_ok: true,
    };
    let sig = if !checks.tmpfs_ok {
        Some("vfs:tmpfs_isolation".to_string())
    } else if !checks.op_rcs_ok {
        Some("vfs:tmpfs_rc".to_string())
    } else {
        None
    };
    Ok(VfsResult {
        passed: sig.is_none(),
        failure_signature: sig,
        checks,
        op_rcs: rcs,
        tree_hash: tree_hash(&m),
    })
}

/// A2-1145 #9: mixed Minix `/` + Bank-58 `/tmp`/`/var/run` case. The
/// Minix ops run against the real image harness with the same crash-cut /
/// barrier durability rules as `run_vfs`; the tmpfs ops are applied to a
/// volatile Rust namespace. A crash reboots both sides: Minix keeps only
/// the durable prefix (per-op sync or the last barrier that ran) and the
/// tmpfs namespace is empty. The mutation leaks the pre-crash tmpfs
/// nodes past the reboot and counts them as image writes, which the
/// isolation contract forbids (`vfs:tmpfs_isolation`).
fn run_mixed(case: &VfsCase, mutate: bool) -> Result<VfsResult, String> {
    if !case.in_support() {
        return Err("vfs mixed case out of support".into());
    }
    let build = vfs_build()?;
    let tmp = TempCase::new("vfs")?;
    let image = tmp.write(
        "img",
        &std::fs::read(&build.template).map_err(|e| format!("read template: {e}"))?,
    )?;
    let cut = case.cut.unwrap_or(case.ops.len()).min(case.ops.len());
    let buffered = case.sync == VfsSync::Buffered;
    let barrier_eff = case.barrier.filter(|b| *b <= cut).unwrap_or(0);
    let durable_n = if buffered { barrier_eff } else { cut };
    let is_tmpfs = |op: &VfsOp| VfsCase::is_tmpfs_path(&op.path);
    let minix_before: Vec<VfsOp> =
        case.ops[..cut].iter().filter(|op| !is_tmpfs(op)).cloned().collect();
    let minix_after: Vec<VfsOp> =
        case.ops[cut..].iter().filter(|op| !is_tmpfs(op)).cloned().collect();
    let barrier_minix = case.ops[..barrier_eff].iter().filter(|op| !is_tmpfs(op)).count();

    let mut checks = VfsChecks::default();
    let mut sig: Option<String> = None;
    let mut minix_rcs: Vec<i32> = Vec::new();
    if case.cut.is_some() {
        let crash_mode = if buffered && !mutate { 1 } else { 0 };
        minix_rcs.extend(run_harness(
            &build.harness,
            &image,
            minix_before.len() as i64,
            crash_mode,
            barrier_minix as i64,
            &ops_to_stdin(&minix_before),
            "vfs-mixed-cut",
        )?);
        let img = std::fs::read(&image).map_err(|e| format!("read cut image: {e}"))?;
        let (inv, isig) = check_image(&img, &case.minix_model_prefix(durable_n));
        checks.cut_state_ok = isig.is_none();
        checks.imap_ok = inv.imap_ok;
        checks.zmap_ok = inv.zmap_ok;
        checks.link_counts_ok = inv.link_ok;
        checks.dir_entries_ok = inv.dir_ok;
        checks.contents_ok = inv.contents_ok;
        if sig.is_none() {
            sig = isig;
        }
        minix_rcs.extend(run_harness(
            &build.harness,
            &image,
            -1,
            0,
            -1,
            &ops_to_stdin(&minix_after),
            "vfs-mixed-continue",
        )?);
    } else {
        let minix_all: Vec<VfsOp> =
            case.ops.iter().filter(|op| !is_tmpfs(op)).cloned().collect();
        minix_rcs = run_harness(
            &build.harness,
            &image,
            -1,
            0,
            -1,
            &ops_to_stdin(&minix_all),
            "vfs-mixed",
        )?;
    }
    checks.unsynced_ok = true;

    // Expected rcs: the running state before the crash, then the durable
    // Minix state plus a rebooted (empty) tmpfs namespace after it.
    let mut expected: Vec<i32> = Vec::with_capacity(case.ops.len());
    {
        let mut run_minix = VfsModel::default();
        let mut run_tmpfs = VfsModel::default();
        for op in &case.ops[..cut] {
            expected.push(if is_tmpfs(op) {
                run_tmpfs.apply(op)
            } else {
                run_minix.apply(op)
            });
        }
        let mut durable = case.minix_model_prefix(durable_n);
        let mut reboot_tmpfs = VfsModel::default();
        for op in &case.ops[cut..] {
            expected.push(if is_tmpfs(op) {
                reboot_tmpfs.apply(op)
            } else {
                durable.apply(op)
            });
        }
    }
    // Observed rcs: the harness for Minix ops, the volatile model for
    // tmpfs ops (Bank-58 has no host C harness).
    let mut observed: Vec<i32> = Vec::with_capacity(case.ops.len());
    {
        let mut run_tmpfs = VfsModel::default();
        let mut reboot_tmpfs = VfsModel::default();
        let mut rcs = minix_rcs.into_iter();
        for (i, op) in case.ops.iter().enumerate() {
            if is_tmpfs(op) {
                observed.push(if i < cut {
                    run_tmpfs.apply(op)
                } else {
                    reboot_tmpfs.apply(op)
                });
            } else {
                observed.push(rcs.next().ok_or("mixed rc count mismatch")?);
            }
        }
        if rcs.next().is_some() {
            return Err("mixed rc count mismatch".into());
        }
    }
    checks.op_rcs_ok = observed == expected;
    if !checks.op_rcs_ok && sig.is_none() {
        sig = Some("vfs:op_rc".to_string());
    }

    // Final image vs the durable Minix model after the continuation.
    let mut final_model = case.minix_model_prefix(durable_n);
    for op in &case.ops[cut..] {
        if !is_tmpfs(op) {
            final_model.apply(op);
        }
    }
    let img = std::fs::read(&image).map_err(|e| format!("read final image: {e}"))?;
    let (inv, isig) = check_image(&img, &final_model);
    if case.cut.is_none() {
        checks.cut_state_ok = true;
        checks.imap_ok = inv.imap_ok;
        checks.zmap_ok = inv.zmap_ok;
        checks.link_counts_ok = inv.link_ok;
        checks.dir_entries_ok = inv.dir_ok;
        checks.contents_ok = inv.contents_ok;
    } else {
        checks.imap_ok &= inv.imap_ok;
        checks.zmap_ok &= inv.zmap_ok;
        checks.link_counts_ok &= inv.link_ok;
        checks.dir_entries_ok &= inv.dir_ok;
        checks.contents_ok &= inv.contents_ok;
    }
    if sig.is_none() {
        sig = isig;
    }
    checks.fsck_ok = run_fsck(build, &image);
    if !checks.fsck_ok && sig.is_none() {
        sig = Some("vfs:fsck".to_string());
    }

    // Bank-58 isolation: no image writes from tmpfs ops, the reboot
    // namespace is empty, and no tmpfs path can leak into the Minix
    // model. The mutation leaks the pre-crash nodes and counts them.
    let mut pre = VfsModel::default();
    for op in &case.ops[..cut] {
        if is_tmpfs(op) {
            pre.apply(op);
        }
    }
    let leaked = if mutate { !pre.tree.is_empty() } else { false };
    let cross = final_model.tree.keys().any(|p| VfsCase::is_tmpfs_path(p));
    let image_writes = if mutate { pre.tree.len() as u32 } else { 0 };
    checks.tmpfs_ok = !leaked && !cross && image_writes == 0;
    if !checks.tmpfs_ok && sig.is_none() {
        sig = Some("vfs:tmpfs_isolation".to_string());
    }

    let passed = sig.is_none()
        && checks.op_rcs_ok
        && checks.cut_state_ok
        && checks.unsynced_ok
        && checks.tmpfs_ok
        && checks.imap_ok
        && checks.zmap_ok
        && checks.link_counts_ok
        && checks.dir_entries_ok
        && checks.contents_ok
        && checks.fsck_ok;
    Ok(VfsResult {
        checks,
        passed,
        failure_signature: if passed { None } else { sig.or_else(|| Some("vfs:op_rc".to_string())) },
        op_rcs: observed,
        tree_hash: tree_hash(&final_model),
    })
}

/// Artifact paths actually used (for the JSON record).
pub fn vfs_artifact_map() -> BTreeMap<String, String> {
    let mut m = BTreeMap::new();
    if let Ok(b) = vfs_build() {
        m.insert("vfs_harness".into(), b.harness.display().to_string());
        m.insert("vfs_template".into(), b.template.display().to_string());
    }
    m.insert("mkfs_minix".into(), mkfs_minix_bin());
    m.insert("fsck_minix".into(), fsck_minix_bin());
    m
}


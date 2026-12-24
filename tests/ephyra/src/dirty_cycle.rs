//! ROCK-P2 Slice 31 `dirty_cycle` (A2-1236): the A2-1198/A2-902 Minix v2
//! volume dirty/clean lifecycle — `mx_mount_rw`, the first-mutation
//! `rw_mark_dirty` flush, `mx_sync`'s flush-then-VALID order, unclean
//! drops, the A2-902 clock stamps, and the pinned guest fsck's verdicts
//! and repair implications — over the staged patched `minix_rw.c` from
//! the read-only A2-1176 worktree, differential against an independent
//! Rust reference model.
//!
//! (The dispatch re-used the name `dirty_mount_fsck`; Slice 29 already
//! owns the boot-policy half, so this slice is named `dirty_cycle` for
//! the volume-lifecycle half, per the A2-1212 name-collision lesson.)
//!
//! Named mutations: `NoMarkDirty` (the first mutation never clears
//! VALID), `NoTouch` (the A2-902 clock never stamps), `StateNotFault`
//! (the guest checker ignores `s_state != 1`), `UnfixDropped` (repair
//! writes VALID despite unrepairable faults).

use crate::case::{DcCase, DcOp, DC_DATA_MAX, DC_NAMES};
use serde::{Deserialize, Serialize};
use std::path::{Path, PathBuf};
use std::process::{Command, Stdio};
use std::sync::atomic::{AtomicUsize, Ordering};
use std::sync::OnceLock;

pub const MX_OK: i64 = 0;
pub const MX_ENOENT: i64 = -2;
pub const MX_EINVAL: i64 = -22;
pub const MX_EROFS: i64 = -30;
pub const MX_MAGIC: u16 = 0x2478;
pub const FSCK_F_STATE: i64 = 0x8000;
pub const FSCK_F_MAGIC: i64 = 0x0001;

/// The staged patched VFS sources in the read-only a2-1176 worktree.
pub fn dc_vfs_dir() -> Result<PathBuf, String> {
    if let Ok(p) = std::env::var("A2_DC_VFS_DIR") {
        let p = PathBuf::from(p);
        if p.join("minix_rw.c").exists() {
            return Ok(p);
        }
        return Err(format!("A2_DC_VFS_DIR={} has no minix_rw.c", p.display()));
    }
    let tree = dc_tree()?;
    let cands = [
        tree.join("build/direct-test/vfs/os/maux/vfs"),
        tree.join("build/direct/vfs-src/os/maux/vfs"),
    ];
    for p in &cands {
        if p.join("minix_rw.c").exists() {
            return Ok(p.clone());
        }
    }
    // A2-2898: a standalone clone has no staged build tree. Stage the
    // pinned Bank-59 VFS sources in-test via the tracked
    // scripts/direct-vfs-src.sh (git archive f16211d6 + b59 patches),
    // the same staging test-trunk-ci.sh performs before cargo test.
    static STAGED: std::sync::OnceLock<Result<PathBuf, String>> = std::sync::OnceLock::new();
    STAGED
        .get_or_init(|| {
            let root = crate::driver::root();
            let dir = crate::tmp::track_path(
                std::env::temp_dir().join("a2-ephyra-dc-vfs-src"),
            );
            let script = root.join("scripts/direct-vfs-src.sh");
            let st = std::process::Command::new("bash")
                .arg(&script)
                .arg(&dir)
                .output()
                .map_err(|e| format!("spawn direct-vfs-src.sh: {e}"))?;
            if !st.status.success() {
                return Err(format!(
                    "direct-vfs-src.sh failed: {}",
                    String::from_utf8_lossy(&st.stderr)
                ));
            }
            let vfs = dir.join("os/maux/vfs");
            if vfs.join("minix_rw.c").exists() {
                Ok(vfs)
            } else {
                Err("direct-vfs-src.sh produced no minix_rw.c".to_string())
            }
        })
        .clone()
        .map_err(|e| format!("{e}; staged minix_rw.c not found (tried {}); set A2_DC_VFS_DIR", cands.iter().map(|p| p.display().to_string()).collect::<Vec<_>>().join(", ")))
}

pub const DC_REV: &str = "ac4afe0065f5913af925b94de2dd4eadc74b34f0";
pub fn dc_files() -> Vec<crate::pin_tree::PinFile<'static>> {
    use crate::pin_tree::PinFile;
    vec![
        PinFile { rel: "apps/maux/fsck_core.h", sha: "901b3006c4b1137c76e37fa88159718f02f73e20e38c5393c74a86a7074ac97a" },
        PinFile { rel: "apps/maux/df_core.h", sha: "ea467a8ac6203d11d0cf3e6617221b50dc9b7ca469d0173652262e3caccc1812" },
        // The a2minix Go tree built by dc_base_image (A2-2701), so the
        // git-object fallback tree can `go build ./cmd/a2minix` at DC_REV.
        PinFile { rel: "go.mod", sha: "0a510c61ee67ec2c3487a147d9860d8dc4af4bb20204e6ac1f800b68235ba92f" },
        PinFile { rel: "go.sum", sha: "d8fec1e0703efd343e5650277ecfca53394dfe16c56b5d973d5f56d847154958" },
        PinFile { rel: "cmd/a2minix/main.go", sha: "e8904f0cee45e97694b988c1b7b339098f8ba7fbd9d1eeb19f0ed50dac548322" },
        PinFile { rel: "cmd/a2minix/write.go", sha: "07b88817cdf342b46c2fa85892dc0059278b56ecfb7c07c54d1c23b9113a9d30" },
        PinFile { rel: "internal/a2minix/export.go", sha: "dfdd78a220ead237c1cf1e60d7552dbd7f1096f384b03c98c83dccd4f80c0195" },
        PinFile { rel: "internal/a2minix/fs.go", sha: "f2aa9bd0731b8e1db398d73d2ed50d66891956c974bca68e6bca5d4ca9128d33" },
        PinFile { rel: "internal/a2minix/fsck.go", sha: "eb856baba4023b2cdcea9dc06af584f5499498d712573cefce6b5eccb4bd4a5d" },
        PinFile { rel: "internal/a2minix/fsck_repair.go", sha: "5e1d272b0e1c421bf1ce2b5cd186817e1fe08d58b51ca1a9b1466a6e5559349f" },
        PinFile { rel: "internal/a2minix/import.go", sha: "30c0926bb27faae25ed63ad574bb0c6d3f81dade464eb1ec81582cdb8eeb845a" },
        PinFile { rel: "internal/a2minix/import_po.go", sha: "dea32dd9939fb2a2d5325cb093901933c38539bf84a6fd11f3e60caf3dbe780f" },
        PinFile { rel: "internal/a2minix/minix.go", sha: "e66268bc83b218a694cd00897c9412f00a18f53665dd7da97c06575b82542d95" },
        PinFile { rel: "internal/a2minix/populate.go", sha: "7ae850e9db95d269c1688bd6cbe34fb724311ba1b2a4880a8b59f797822a4796" },
        PinFile { rel: "internal/a2minix/writeops.go", sha: "d60584bf90088055d56b34e68cbe78903ce9b5fa1e0500e18620026803904ad7" },
        PinFile { rel: "internal/prodos/prodos.go", sha: "783fa2f669250869264e35d42652942afe6d5879e684c2e023700709b9424f0a" },
    ]
}
fn dc_cands() -> Vec<PathBuf> {
    let mut cands = Vec::new();
    if let Ok(p) = std::env::var("A2_DC_TREE") { cands.push(PathBuf::from(p)); }
    let root = crate::driver::root();
    if let Some(parent) = root.parent() { cands.push(parent.join("a2-1176")); }
    cands.push(root);
    cands
}
pub fn dc_tree() -> Result<PathBuf, String> {
    crate::pin_tree::resolve_pinned_tree(&dc_cands(), DC_REV, &dc_files())
}
pub fn dc_pins(tree: &Path) -> Vec<(&'static str, bool)> {
    vec![
        ("apps/maux/fsck_core.h sha", crate::sha256::sha256_hex(&std::fs::read(tree.join("apps/maux/fsck_core.h")).unwrap_or_default()) == "901b3006c4b1137c76e37fa88159718f02f73e20e38c5393c74a86a7074ac97a"),
        ("apps/maux/df_core.h sha", crate::sha256::sha256_hex(&std::fs::read(tree.join("apps/maux/df_core.h")).unwrap_or_default()) == "ea467a8ac6203d11d0cf3e6617221b50dc9b7ca469d0173652262e3caccc1812"),
    ]
}


fn dc_maux_dir() -> Result<PathBuf, String> {
    Ok(dc_tree()?.join("apps/maux"))
}

/// Files copied into the build dir (staged VFS + pinned fsck core).
const DC_COPIES: &[(&str, &str)] = &[
    ("minix_rw.c", "$VFS/minix_rw.c"),
    ("minix_ro.c", "$VFS/minix_ro.c"),
    ("minix_rw.h", "$VFS/minix_rw.h"),
    ("minix_ro.h", "$VFS/minix_ro.h"),
    ("fsck_core.h", "$MAUX/fsck_core.h"),
    ("df_core.h", "$MAUX/df_core.h"),
    ("b59ref.h", "$DIRECT/b59ref.h"),
];

fn dc_source(name: &str) -> Result<PathBuf, String> {
    let vfs = dc_vfs_dir()?;
    let maux = dc_maux_dir()?;
    Ok(match name {
        "minix_rw.c" => vfs.join("minix_rw.c"),
        "minix_ro.c" => vfs.join("minix_ro.c"),
        "minix_rw.h" => vfs.join("minix_rw.h"),
        "minix_ro.h" => vfs.join("minix_ro.h"),
        "fsck_core.h" => maux.join("fsck_core.h"),
        "df_core.h" => maux.join("df_core.h"),
        // The staged minix_ro.c includes b59ref.h (A2-2701): prefer a
        // staged sibling os/maux/direct, else the worktree's own copy.
        "b59ref.h" => {
            let staged = vfs.parent().map(|p| p.join("direct/b59ref.h"));
            match staged {
                Some(p) if p.exists() => p,
                _ => crate::driver::root().join("os/maux/direct/b59ref.h"),
            }
        }
        _ => return Err(format!("unknown source {name}")),
    })
}

/// Build once the pinned a2minix tool and a minimal clean fixture.
pub fn dc_base_image() -> Result<PathBuf, String> {
    static BASE: OnceLock<Result<PathBuf, String>> = OnceLock::new();
    BASE.get_or_init(build_base).as_ref().map(|p| p.clone()).map_err(|e| e.clone())
}

fn go_bin() -> String {
    std::env::var("A2_GO").unwrap_or_else(|_| "go".to_string())
}

fn build_base() -> Result<PathBuf, String> {
    if let Ok(p) = std::env::var("A2_DC_BASE") {
        let p = PathBuf::from(p);
        if p.exists() {
            return Ok(p);
        }
        return Err(format!("A2_DC_BASE={} does not exist", p.display()));
    }
    // Serialize fixture construction within this process and key the
    // fixture dir by pid: rock-parallel races on a shared fixed path
    // (A2-3629, same shape as dmf::build_base).
    static FIXTURE_LOCK: std::sync::Mutex<()> = std::sync::Mutex::new(());
    let _guard = FIXTURE_LOCK.lock().unwrap_or_else(|e| e.into_inner());
    let tree = dc_tree()?;
    let dir = crate::tmp::track_path(
        std::env::temp_dir().join(format!("a2-ephyra-dc-fixture-{}", std::process::id())),
    );
    std::fs::create_dir_all(&dir).map_err(|e| format!("mkdir {}: {e}", dir.display()))?;
    let a2m = dir.join("a2minix");
    if !a2m.exists() {
        let tmp = dir.join(format!("a2minix.tmp.{}", std::process::id()));
        let st = Command::new(go_bin())
            .arg("build")
            .arg("-o")
            .arg(&tmp)
            .arg("./cmd/a2minix")
            .current_dir(&tree)
            .env("GOFLAGS", "-buildvcs=false")
            .env("GOPROXY", "off")
            .env("GOCACHE", dir.join("gocache"))
            .output()
            .map_err(|e| format!("spawn go: {e}"))?;
        if !st.status.success() {
            return Err(format!(
                "go build a2minix failed: {}",
                String::from_utf8_lossy(&st.stderr)
            ));
        }
        std::fs::rename(&tmp, &a2m).map_err(|e| format!("rename a2minix: {e}"))?;
    }
    let base = dir.join("base.minix");
    if !base.exists() {
        let tmp = dir.join(format!("base.tmp.{}", std::process::id()));
        let st = Command::new(&a2m)
            .args(["mkfs", "-2", "-n", "30", "-i", "16", "-z", "32"])
            .arg(&tmp)
            .output()
            .map_err(|e| format!("spawn mkfs: {e}"))?;
        if !st.status.success() {
            return Err(format!("mkfs failed: {}", String::from_utf8_lossy(&st.stderr)));
        }
        std::fs::rename(&tmp, &base).map_err(|e| format!("rename base: {e}"))?;
    }
    Ok(base)
}

fn base_sb() -> Result<[u8; 1024], String> {
    static SB: OnceLock<Result<[u8; 1024], String>> = OnceLock::new();
    SB.get_or_init(|| {
        let p = dc_base_image()?;
        let img = std::fs::read(&p).map_err(|e| format!("read base: {e}"))?;
        if img.len() < 2048 {
            return Err("base image too short".into());
        }
        let mut sb = [0u8; 1024];
        sb.copy_from_slice(&img[1024..2048]);
        Ok(sb)
    })
    .as_ref()
    .map(|s| *s)
    .map_err(|e| e.clone())
}

// ---- the harness ----

const DC_HARNESS: &str = r#"/* A2-1236 dirty_cycle harness: the pinned minix_rw core + the pinned
 * guest fsck core over one image file, driven by a script. One record
 * line per op:
 *   X op rc state magic mounted sbfnv clen cfnv atime mtime ctime
 *     mask reprc poststate postmask
 * where sbfnv hashes the superblock zone with the s_state bytes zeroed
 * and "-" means not applicable. */
#define _POSIX_C_SOURCE 200809L
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "minix_rw.h"

#define FSCK_MAX_DEPTH 16
#include "fsck_core.h"

#define DC_DATA 4096

static int g_fd = -1;
static mx_fs_t g_fs;
static int g_mounted;
static uint8_t g_sb[1024];

static int rblk(void *ctx, uint32_t blk, uint8_t *buf)
{
    (void)ctx;
    return pread(g_fd, buf, MX_BLOCK512, (off_t)blk * MX_BLOCK512) == (ssize_t)MX_BLOCK512 ? 0 : -1;
}
static int wblk(void *ctx, uint32_t blk, const uint8_t *buf)
{
    (void)ctx;
    return pwrite(g_fd, buf, MX_BLOCK512, (off_t)blk * MX_BLOCK512) == (ssize_t)MX_BLOCK512 ? 0 : -1;
}

static unsigned rd16(const uint8_t *p)
{
    return (unsigned)p[0] | ((unsigned)p[1] << 8);
}

static unsigned long long fnv1a(const uint8_t *p, unsigned n)
{
    unsigned long long h = 1469598103934665603ULL;
    unsigned i;
    for (i = 0; i < n; i++) {
        h ^= p[i];
        h *= 1099511628211ULL;
    }
    return h;
}

static void read_sb(void)
{
    ssize_t n = pread(g_fd, g_sb, 1024, 1024);
    (void)n;
}

static unsigned long long sbfnv(void)
{
    uint8_t b[1024];
    memcpy(b, g_sb, 1024);
    b[18] = 0;
    b[19] = 0;
    return fnv1a(b, 1024);
}

static void emit(const char *op, int rc, long clen, unsigned long long cfnv,
                 long at, long mt, long ct, long mask, long reprc, long poststate, long postmask)
{
    read_sb();
    printf("X %s %d %u %u %d %016llx ", op, rc, rd16(g_sb + 18), rd16(g_sb + 16),
           g_mounted, sbfnv());
    if (clen >= 0)
        printf("%ld %016llx ", clen, cfnv);
    else
        printf("- - ");
    if (at >= 0)
        printf("%ld %ld %ld ", at, mt, ct);
    else
        printf("- - - ");
    if (mask >= 0)
        printf("%ld ", mask);
    else
        printf("- ");
    if (reprc >= 0)
        printf("%ld ", reprc);
    else
        printf("- ");
    if (poststate >= 0)
        printf("%ld ", poststate);
    else
        printf("- ");
    if (postmask >= 0)
        printf("%ld", postmask);
    else
        printf("-");
    printf("\n");
    fflush(stdout);
}

struct ioctx { int fd; };

static int rzone(void *v, unsigned long zone, unsigned char *buf)
{
    struct ioctx *io = (struct ioctx *)v;
    unsigned got = 0;
    if (lseek(io->fd, (long)(zone * 1024UL), SEEK_SET) < 0)
        return -1;
    while (got < 1024u) {
        int r = read(io->fd, buf + got, 1024u - got);
        if (r <= 0)
            return -1;
        got += (unsigned)r;
    }
    return 0;
}

static int wzone(void *v, unsigned long zone, const unsigned char *buf)
{
    struct ioctx *io = (struct ioctx *)v;
    unsigned done = 0;
    if (lseek(io->fd, (long)(zone * 1024UL), SEEK_SET) < 0)
        return -1;
    while (done < 1024u) {
        int r = write(io->fd, buf + done, 1024u - done);
        if (r <= 0)
            return -1;
        done += (unsigned)r;
    }
    return 0;
}

static long fsck_once(int repair, long *reprc_out)
{
    static struct fsck_ctx ctx;
    static uint8_t sbc[1024];
    struct ioctx io;
    struct fsck_result res;
    unsigned repaired = 0;
    io.fd = g_fd;
    if (lseek(g_fd, 1024, SEEK_SET) < 0 || read(g_fd, sbc, 1024) != 1024) {
        if (reprc_out)
            *reprc_out = 8;
        return -1;
    }
    memset(&res, 0, sizeof res);
    if (repair) {
        int rc = fsck_repair(&ctx, rzone, &io, wzone, &io, sbc, &res, &repaired);
        if (reprc_out)
            *reprc_out = rc;
    } else {
        (void)fsck_run(&ctx, rzone, &io, sbc, &res);
        if (reprc_out)
            *reprc_out = -1;
    }
    return (long)res.mask;
}

static void mkpath(char *out, unsigned name)
{
    snprintf(out, 8, "/f%u", name);
}

static long cat_file(unsigned name, unsigned long long *h, int *rc_out)
{
    char path[8];
    uint16_t ino;
    mx_inode_t in;
    static uint8_t buf[DC_DATA];
    uint32_t len;
    int32_t r;
    int rc;
    mkpath(path, name);
    rc = mx_lookup(&g_fs, path, &ino, &in);
    if (rc != MX_OK) {
        *rc_out = rc;
        return -1;
    }
    len = in.size > sizeof buf ? (uint32_t)sizeof buf : in.size;
    r = mx_read(&g_fs, &in, 0, buf, len);
    if (r < 0) {
        *rc_out = MX_EIO;
        return -1;
    }
    *h = fnv1a(buf, (unsigned)r);
    *rc_out = 0;
    return r;
}

int main(void)
{
    static char line[65536];
    const char *img = getenv("A2_DC_IMG");
    g_fd = open(img, O_RDWR);
    if (g_fd < 0) {
        printf("E img\n");
        return 2;
    }
    while (fgets(line, (int)sizeof line, stdin)) {
        char *nl = strchr(line, '\n');
        if (nl)
            *nl = '\0';
        if (!strncmp(line, "PK ", 3)) {
            unsigned off = 0, val = 0;
            uint8_t b;
            if (sscanf(line + 3, "%u %u", &off, &val) != 2) {
                printf("E proto\n");
                return 2;
            }
            b = (uint8_t)val;
            if (pwrite(g_fd, &b, 1, (off_t)off) != 1) {
                printf("E poke\n");
                return 2;
            }
            emit("poke", 0, -1, 0, -1, -1, -1, -1, -1, -1, -1);
        } else if (!strncmp(line, "NW ", 3)) {
            extern uint32_t mx_now;
            mx_now = (uint32_t)strtoul(line + 3, NULL, 10);
            emit("now", 0, -1, 0, -1, -1, -1, -1, -1, -1, -1);
        } else if (!strcmp(line, "MO")) {
            int rc = g_mounted ? MX_EINVAL : mx_mount_rw(&g_fs, rblk, wblk, NULL, 0);
            if (rc == MX_OK)
                g_mounted = 1;
            emit("mount", rc, -1, 0, -1, -1, -1, -1, -1, -1, -1);
        } else if (!strncmp(line, "MK ", 3)) {
            static char hex[8192];
            unsigned name = 0;
            char path[8];
            uint16_t ino = 0;
            size_t dn, i;
            long at = -1, mt = -1, ct = -1;
            int rc;
            if (sscanf(line + 3, "%u %8191s", &name, hex) != 2)
                hex[0] = '\0';
            if (!g_mounted) {
                emit("mk", MX_EROFS, -1, 0, -1, -1, -1, -1, -1, -1, -1);
                continue;
            }
            mkpath(path, name);
            rc = mx_create(&g_fs, path, 0644, &ino);
            if (rc == MX_OK) {
                dn = strlen(hex) / 2;
                if (dn) {
                    static uint8_t buf[DC_DATA];
                    int32_t w;
                    for (i = 0; i < dn && i < sizeof buf; i++) {
                        unsigned hi = 0, lo = 0;
                        int c = hex[2 * i], d = hex[2 * i + 1];
                        hi = (c >= '0' && c <= '9') ? (unsigned)(c - '0') : (unsigned)(c - 'a' + 10);
                        lo = (d >= '0' && d <= '9') ? (unsigned)(d - '0') : (unsigned)(d - 'a' + 10);
                        buf[i] = (uint8_t)((hi << 4) | lo);
                    }
                    if (dn > sizeof buf)
                        dn = sizeof buf;
                    w = mx_write(&g_fs, ino, 0, buf, (uint32_t)dn);
                    if (w != (int32_t)dn)
                        rc = MX_EIO;
                }
                {
                    mx_inode_t in;
                    if (mx_read_inode(&g_fs, ino, &in) == MX_OK) {
                        at = (long)in.atime;
                        mt = (long)in.mtime;
                        ct = (long)in.ctime;
                    }
                }
            }
            emit("mk", rc, -1, 0, at, mt, ct, -1, -1, -1, -1);
        } else if (!strcmp(line, "SY")) {
            int rc = g_mounted ? mx_sync(&g_fs) : MX_EROFS;
            emit("sync", rc, -1, 0, -1, -1, -1, -1, -1, -1, -1);
        } else if (!strcmp(line, "DR")) {
            g_mounted = 0;
            emit("drop", 0, -1, 0, -1, -1, -1, -1, -1, -1, -1);
        } else if (!strncmp(line, "CA ", 3)) {
            unsigned name = (unsigned)strtoul(line + 3, NULL, 10);
            unsigned long long h = 0;
            int rc = MX_EROFS;
            long len = -1;
            if (g_mounted)
                len = cat_file(name, &h, &rc);
            emit("cat", rc, len, h, -1, -1, -1, -1, -1, -1, -1);
        } else if (!strncmp(line, "ST ", 3)) {
            unsigned name = (unsigned)strtoul(line + 3, NULL, 10);
            char path[8];
            uint16_t ino;
            mx_inode_t in;
            long at = -1, mt = -1, ct = -1;
            int rc = MX_EROFS;
            if (g_mounted) {
                mkpath(path, name);
                rc = mx_lookup(&g_fs, path, &ino, &in);
                if (rc == MX_OK) {
                    at = (long)in.atime;
                    mt = (long)in.mtime;
                    ct = (long)in.ctime;
                }
            }
            emit("stat", rc, -1, 0, at, mt, ct, -1, -1, -1, -1);
        } else if (!strcmp(line, "FS")) {
            long m = fsck_once(0, NULL);
            emit("fsck", 0, -1, 0, -1, -1, -1, m, -1, -1, -1);
        } else if (!strcmp(line, "FR")) {
            long reprc = 0;
            long m = fsck_once(1, &reprc);
            long poststate;
            long postmask;
            read_sb();
            poststate = (long)rd16(g_sb + 18);
            postmask = fsck_once(0, NULL);
            emit("repair", 0, -1, 0, -1, -1, -1, m, reprc, poststate, postmask);
        } else if (!strcmp(line, "DONE")) {
            break;
        } else {
            printf("E proto\n");
            return 2;
        }
    }
    close(g_fd);
    return 0;
}
"#;

/// One mutation of the device under test.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "snake_case")]
pub enum DcMut {
    Clean,
    /// The first mutation never clears VALID (the volume stays clean on
    /// disk across a crash).
    NoMarkDirty,
    /// The A2-902 clock never stamps inode times.
    NoTouch,
    /// The checker no longer treats s_state != 1 as a fault.
    StateNotFault,
    /// The repair writes VALID despite unrepairable faults.
    UnfixDropped,
}

const MARK_NEEDLE: &str = "\
int rw_mark_dirty(mx_fs_t *fs)
{
    uint8_t *sb;
    if (!fs->s_state)
        return MX_OK;           /* A2-902: already dirty on the volume */
    sb = mx_cache_get_mut(fs, (uint32_t)1);
    if (!sb)
        return MX_EIO;
    sb[18] = 0;
    sb[19] = 0; /* s_state = dirty */
    fs->s_state = 0;
    return mx_flush(fs);
}";
const MARK_REPL: &str = "\
int rw_mark_dirty(mx_fs_t *fs)
{
    (void)fs;
    return MX_OK; /* A2-1236 mutation: the volume is never marked dirty */
}";

const TOUCH_NEEDLE: &str = "\
    const uint8_t *n = (const uint8_t *)&mx_now;
    uint8_t *p = (uint8_t *)in;

    if (!n[3])
        return;";
const TOUCH_REPL: &str = "\
    const uint8_t *n = (const uint8_t *)&mx_now;
    uint8_t *p = (uint8_t *)in;

    return; /* A2-1236 mutation: never stamp */
    if (!n[3])
        return;";

const STATE_NEEDLE: &str = "\
    if (c->sb.state != 1)
        fc_fault(c, FSCK_F_STATE);";
const STATE_REPL: &str = "\
    if (0)
        fc_fault(c, FSCK_F_STATE); /* A2-1236 mutation: dirty means clean */";

const UNFIX_PRE_NEEDLE: &str = "\
    if (first.mask & ~(unsigned long)FSCK_REPAIRABLE_MASK)
        return FSCK_RC_UNFIX;             /* fail closed: zero writes */";
const UNFIX_PRE_REPL: &str = "\
    /* A2-1236 mutation: the pre-repair fail-closed check is disabled */";
const UNFIX_POST_NEEDLE: &str = "\
    if (again.mask & ~(unsigned long)FSCK_F_STATE) {
        *out = again;
        return FSCK_RC_UNFIX;             /* repairs applied but not clean; never mark VALID */
    }";
const UNFIX_POST_REPL: &str = "\
    /* A2-1236 mutation: the post-repair fail-closed check is disabled */";

fn patch(text: &str, needle: &str, repl: &str, what: &str) -> Result<String, String> {
    let hits = text.matches(needle).count();
    if hits != 1 {
        return Err(format!("{what} mutation site not unique ({hits} hits)"));
    }
    Ok(text.replace(needle, repl))
}

fn build_dir(mode: DcMut) -> PathBuf {
    let tag = match mode {
        DcMut::Clean => "clean",
        DcMut::NoMarkDirty => "no-mark-dirty",
        DcMut::NoTouch => "no-touch",
        DcMut::StateNotFault => "state-not-fault",
        DcMut::UnfixDropped => "unfix-dropped",
    };
    crate::tmp::track_path(std::env::temp_dir().join(format!("a2-ephyra-dc-{}-{tag}", std::process::id())))
}

fn build_exe(mode: DcMut) -> Result<PathBuf, String> {
    let dir = build_dir(mode);
    std::fs::create_dir_all(&dir).map_err(|e| format!("mkdir {}: {e}", dir.display()))?;
    for (name, _) in DC_COPIES {
        let src = dc_source(name)?;
        let text = std::fs::read_to_string(&src).map_err(|e| format!("read {name}: {e}"))?;
        let text = match (mode, *name) {
            (DcMut::NoMarkDirty, "minix_rw.c") => {
                patch(&text, MARK_NEEDLE, MARK_REPL, "NoMarkDirty")?
            }
            (DcMut::NoTouch, "minix_rw.c") => patch(&text, TOUCH_NEEDLE, TOUCH_REPL, "NoTouch")?,
            (DcMut::StateNotFault, "fsck_core.h") => {
                patch(&text, STATE_NEEDLE, STATE_REPL, "StateNotFault")?
            }
            (DcMut::UnfixDropped, "fsck_core.h") => {
                let t = patch(&text, UNFIX_PRE_NEEDLE, UNFIX_PRE_REPL, "UnfixDropped-pre")?;
                patch(&t, UNFIX_POST_NEEDLE, UNFIX_POST_REPL, "UnfixDropped-post")?
            }
            _ => text,
        };
        std::fs::write(dir.join(name), text).map_err(|e| format!("write {name}: {e}"))?;
    }
    std::fs::write(dir.join("dc_harness.c"), DC_HARNESS)
        .map_err(|e| format!("write harness: {e}"))?;
    let gcc = std::env::var("A2_GCC").unwrap_or_else(|_| "gcc".to_string());
    let exe = dir.join("dc");
    let st = Command::new(&gcc)
        .args([
            "-std=c99",
            "-Wall",
            "-Wextra",
            "-Werror",
            "-O2",
            "-D_POSIX_C_SOURCE=200809L",
            "-D_DEFAULT_SOURCE",
        ])
        .arg("-I")
        .arg(dc_tree()?.join("os/maux/direct"))
        .arg("-I")
        .arg(&dir)
        .arg(dir.join("dc_harness.c"))
        .arg(dir.join("minix_rw.c"))
        .arg(dir.join("minix_ro.c"))
        .arg("-o")
        .arg(&exe)
        .output()
        .map_err(|e| format!("spawn gcc: {e}"))?;
    if !st.status.success() {
        return Err(format!("gcc dirty_cycle failed: {}", String::from_utf8_lossy(&st.stderr)));
    }
    Ok(exe)
}

fn exe(mode: DcMut) -> Result<&'static PathBuf, String> {
    static S: [OnceLock<Result<PathBuf, String>>; 5] = [
        OnceLock::new(),
        OnceLock::new(),
        OnceLock::new(),
        OnceLock::new(),
        OnceLock::new(),
    ];
    let i = match mode {
        DcMut::Clean => 0,
        DcMut::NoMarkDirty => 1,
        DcMut::NoTouch => 2,
        DcMut::StateNotFault => 3,
        DcMut::UnfixDropped => 4,
    };
    S[i].get_or_init(|| build_exe(mode)).as_ref().map_err(|e| e.clone())
}

fn work_dir() -> Result<PathBuf, String> {
    static SEQ: AtomicUsize = AtomicUsize::new(0);
    let n = SEQ.fetch_add(1, Ordering::Relaxed);
    let dir = crate::tmp::track_path(std::env::temp_dir().join(format!("a2-ephyra-dc-work-{}-{n}", std::process::id())));
    std::fs::create_dir_all(&dir).map_err(|e| format!("mkdir {}: {e}", dir.display()))?;
    Ok(dir)
}

fn hexs(b: &[u8]) -> String {
    b.iter().map(|x| format!("{x:02x}")).collect()
}

fn render_script(case: &DcCase) -> String {
    let mut s = String::new();
    for op in &case.ops {
        match op {
            DcOp::Poke { off, val } => s.push_str(&format!("PK {off} {val}\n")),
            DcOp::Now { t } => s.push_str(&format!("NW {t}\n")),
            DcOp::Mount => s.push_str("MO\n"),
            DcOp::MkFile { name, data } => {
                s.push_str(&format!("MK {name} {}\n", if data.is_empty() { "-".into() } else { hexs(data) }))
            }
            DcOp::Sync => s.push_str("SY\n"),
            DcOp::Drop => s.push_str("DR\n"),
            DcOp::Cat { name } => s.push_str(&format!("CA {name}\n")),
            DcOp::Stat { name } => s.push_str(&format!("ST {name}\n")),
            DcOp::Fsck => s.push_str("FS\n"),
            DcOp::Repair => s.push_str("FR\n"),
        }
    }
    s.push_str("DONE\n");
    s
}

fn run_script(exe: &Path, script: &str, img: &Path) -> Result<Vec<u8>, String> {
    use std::io::Write as _;
    let mut child = Command::new(exe)
        .env("A2_DC_IMG", img)
        .stdin(Stdio::piped())
        .stdout(Stdio::piped())
        .stderr(Stdio::piped())
        .spawn()
        .map_err(|e| format!("spawn dirty_cycle harness: {e}"))?;
    child
        .stdin
        .as_mut()
        .ok_or("no stdin")?
        .write_all(script.as_bytes())
        .map_err(|e| format!("write dirty_cycle harness: {e}"))?;
    let out = child.wait_with_output().map_err(|e| format!("wait dirty_cycle harness: {e}"))?;
    if !out.status.success() {
        return Err(format!(
            "dirty_cycle harness exit {:?}: {}",
            out.status.code(),
            String::from_utf8_lossy(&out.stderr)
        ));
    }
    Ok(out.stdout)
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct DcRec {
    pub op: String,
    pub rc: i64,
    pub state: u16,
    pub magic: u16,
    pub mounted: bool,
    pub sbfnv: u64,
    pub clen: Option<i64>,
    pub cfnv: Option<u64>,
    pub times: Option<(u32, u32, u32)>,
    pub mask: Option<i64>,
    pub reprc: Option<i64>,
    pub poststate: Option<u16>,
    pub postmask: Option<i64>,
}

fn num<T: std::str::FromStr>(s: &str) -> Result<T, String> {
    s.parse::<T>().map_err(|_| format!("bad number {s:?}"))
}

pub fn parse_output(text: &str) -> Result<Vec<DcRec>, String> {
    let mut out = Vec::new();
    for line in text.lines() {
        let f: Vec<&str> = line.split_whitespace().collect();
        if f.is_empty() {
            continue;
        }
        if f[0] != "X" || f.len() != 16 {
            return Err(format!("harness protocol error {line:?}"));
        }
        fn opt(s: &str) -> Option<&str> {
            if s == "-" {
                None
            } else {
                Some(s)
            }
        }
        let times = match (opt(f[9]), opt(f[10]), opt(f[11])) {
            (Some(a), Some(b), Some(c)) => {
                Some((num::<u32>(a)?, num::<u32>(b)?, num::<u32>(c)?))
            }
            _ => None,
        };
        out.push(DcRec {
            op: f[1].to_string(),
            rc: num(f[2])?,
            state: num(f[3])?,
            magic: num(f[4])?,
            mounted: num::<i64>(f[5])? != 0,
            sbfnv: u64::from_str_radix(f[6], 16).map_err(|_| "bad sbfnv")?,
            clen: opt(f[7]).map(num::<i64>).transpose()?,
            cfnv: opt(f[8]).map(|s| u64::from_str_radix(s, 16).map_err(|_| "bad cfnv")).transpose()?,
            times,
            mask: opt(f[12]).map(num::<i64>).transpose()?,
            reprc: opt(f[13]).map(num::<i64>).transpose()?,
            poststate: opt(f[14]).map(num::<u16>).transpose()?,
            postmask: opt(f[15]).map(num::<i64>).transpose()?,
        });
    }
    Ok(out)
}

// ---- the reference specification ----

fn fnv1a(bytes: &[u8]) -> u64 {
    let mut h: u64 = 1469598103934665603;
    for &b in bytes {
        h ^= b as u64;
        h = h.wrapping_mul(1099511628211);
    }
    h
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct RefRec {
    pub op: &'static str,
    pub rc: i64,
    pub state: u16,
    pub magic: u16,
    pub mounted: bool,
    pub sbfnv: u64,
    pub clen: Option<i64>,
    pub cfnv: Option<u64>,
    pub times: Option<(u32, u32, u32)>,
    /// The pre-op on-disk state (the repair implications use it).
    pub pre_state: u16,
    pub state_dirty: bool,
    pub magic_bad: bool,
    /// A lossy unclean drop happened earlier: file contents and inode
    /// times on disk are no longer fully predictable (the zone cache can
    /// evict unsynced zones), so the content families stop comparing.
    pub crashed: bool,
}

struct RefState {
    sb: [u8; 1024],
    mounted: bool,
    now: u32,
    crashed: bool,
    live: std::collections::BTreeMap<u8, (Vec<u8>, (u32, u32, u32))>,
    synced: std::collections::BTreeMap<u8, (Vec<u8>, (u32, u32, u32))>,
}

fn sb_state(sb: &[u8; 1024]) -> u16 {
    (sb[18] as u16) | ((sb[19] as u16) << 8)
}
fn sb_magic(sb: &[u8; 1024]) -> u16 {
    (sb[16] as u16) | ((sb[17] as u16) << 8)
}
fn sb_fnv(sb: &[u8; 1024]) -> u64 {
    let mut b = *sb;
    b[18] = 0;
    b[19] = 0;
    fnv1a(&b)
}

/// Replay the script through the reference model. Repair ops resynchronize
/// the superblock state from the observed post-state (the repair family
/// checks the implications instead of predicting the opaque outcome).
pub fn ref_replay(case: &DcCase, base_sb: &[u8; 1024], observed: &[DcRec]) -> Vec<RefRec> {
    let mut st = RefState {
        sb: *base_sb,
        mounted: false,
        now: 0,
        crashed: false,
        live: Default::default(),
        synced: Default::default(),
    };
    let mut out = Vec::new();
    for (i, op) in case.ops.iter().enumerate() {
        let pre_state = sb_state(&st.sb);
        let r = match op {
            DcOp::Poke { off, val } => {
                st.sb[(off - 1024) as usize] = *val;
                RefRec {
                    op: "poke",
                    rc: 0,
                    state: sb_state(&st.sb),
                    magic: sb_magic(&st.sb),
                    mounted: st.mounted,
                    sbfnv: sb_fnv(&st.sb),
                    clen: None,
                    cfnv: None,
                    times: None,
                    pre_state,
                    state_dirty: sb_state(&st.sb) != 1,
                    magic_bad: sb_magic(&st.sb) != MX_MAGIC,
                    crashed: st.crashed,
                }
            }
            DcOp::Now { t } => {
                st.now = *t;
                RefRec {
                    op: "now",
                    rc: 0,
                    state: sb_state(&st.sb),
                    magic: sb_magic(&st.sb),
                    mounted: st.mounted,
                    sbfnv: sb_fnv(&st.sb),
                    clen: None,
                    cfnv: None,
                    times: None,
                    pre_state,
                    state_dirty: sb_state(&st.sb) != 1,
                    magic_bad: sb_magic(&st.sb) != MX_MAGIC,
                    crashed: st.crashed,
                }
            }
            DcOp::Mount => {
                let rc = if st.mounted {
                    MX_EINVAL
                } else if sb_magic(&st.sb) != MX_MAGIC {
                    MX_EINVAL
                } else {
                    st.mounted = true;
                    st.live = st.synced.clone();
                    0
                };
                RefRec {
                    op: "mount",
                    rc,
                    state: sb_state(&st.sb),
                    magic: sb_magic(&st.sb),
                    mounted: st.mounted,
                    sbfnv: sb_fnv(&st.sb),
                    clen: None,
                    cfnv: None,
                    times: None,
                    pre_state,
                    state_dirty: sb_state(&st.sb) != 1,
                    magic_bad: sb_magic(&st.sb) != MX_MAGIC,
                    crashed: st.crashed,
                }
            }
            DcOp::MkFile { name, data } => {
                let mut times = None;
                let rc = if !st.mounted {
                    MX_EROFS
                } else if st.live.contains_key(name) {
                    -17
                } else {
                    if sb_state(&st.sb) != 0 {
                        st.sb[18] = 0;
                        st.sb[19] = 0;
                    }
                    let stamp = if st.now >> 24 != 0 {
                        (st.now, st.now, st.now)
                    } else {
                        (0, 0, 0)
                    };
                    st.live.insert(*name, (data.clone(), stamp));
                    times = Some(stamp);
                    0
                };
                RefRec {
                    op: "mk",
                    rc,
                    state: sb_state(&st.sb),
                    magic: sb_magic(&st.sb),
                    mounted: st.mounted,
                    sbfnv: sb_fnv(&st.sb),
                    clen: None,
                    cfnv: None,
                    times,
                    pre_state,
                    state_dirty: sb_state(&st.sb) != 1,
                    magic_bad: sb_magic(&st.sb) != MX_MAGIC,
                    crashed: st.crashed,
                }
            }
            DcOp::Sync => {
                let rc = if !st.mounted {
                    MX_EROFS
                } else {
                    st.sb[18] = 1;
                    st.sb[19] = 0;
                    st.synced = st.live.clone();
                    0
                };
                RefRec {
                    op: "sync",
                    rc,
                    state: sb_state(&st.sb),
                    magic: sb_magic(&st.sb),
                    mounted: st.mounted,
                    sbfnv: sb_fnv(&st.sb),
                    clen: None,
                    cfnv: None,
                    times: None,
                    pre_state,
                    state_dirty: sb_state(&st.sb) != 1,
                    magic_bad: sb_magic(&st.sb) != MX_MAGIC,
                    crashed: st.crashed,
                }
            }
            DcOp::Drop => {
                if st.live != st.synced {
                    st.crashed = true;
                }
                st.mounted = false;
                RefRec {
                    op: "drop",
                    rc: 0,
                    state: sb_state(&st.sb),
                    magic: sb_magic(&st.sb),
                    mounted: false,
                    sbfnv: sb_fnv(&st.sb),
                    clen: None,
                    cfnv: None,
                    times: None,
                    pre_state,
                    state_dirty: sb_state(&st.sb) != 1,
                    magic_bad: sb_magic(&st.sb) != MX_MAGIC,
                    crashed: st.crashed,
                }
            }
            DcOp::Cat { name } => {
                let mut clen = None;
                let mut cfnv = None;
                let rc = if !st.mounted {
                    MX_EROFS
                } else if let Some((data, _)) = st.live.get(name) {
                    clen = Some(data.len() as i64);
                    cfnv = Some(fnv1a(data));
                    0
                } else {
                    MX_ENOENT
                };
                RefRec {
                    op: "cat",
                    rc,
                    state: sb_state(&st.sb),
                    magic: sb_magic(&st.sb),
                    mounted: st.mounted,
                    sbfnv: sb_fnv(&st.sb),
                    clen,
                    cfnv,
                    times: None,
                    pre_state,
                    state_dirty: sb_state(&st.sb) != 1,
                    magic_bad: sb_magic(&st.sb) != MX_MAGIC,
                    crashed: st.crashed,
                }
            }
            DcOp::Stat { name } => {
                let mut times = None;
                let rc = if !st.mounted {
                    MX_EROFS
                } else if let Some((_, t)) = st.live.get(name) {
                    times = Some(*t);
                    0
                } else {
                    MX_ENOENT
                };
                RefRec {
                    op: "stat",
                    rc,
                    state: sb_state(&st.sb),
                    magic: sb_magic(&st.sb),
                    mounted: st.mounted,
                    sbfnv: sb_fnv(&st.sb),
                    clen: None,
                    cfnv: None,
                    times,
                    pre_state,
                    state_dirty: sb_state(&st.sb) != 1,
                    magic_bad: sb_magic(&st.sb) != MX_MAGIC,
                    crashed: st.crashed,
                }
            }
            DcOp::Fsck => RefRec {
                op: "fsck",
                rc: 0,
                state: sb_state(&st.sb),
                magic: sb_magic(&st.sb),
                mounted: st.mounted,
                sbfnv: sb_fnv(&st.sb),
                clen: None,
                cfnv: None,
                times: None,
                pre_state,
                state_dirty: sb_state(&st.sb) != 1,
                magic_bad: sb_magic(&st.sb) != MX_MAGIC,
                crashed: st.crashed,
            },
            DcOp::Repair => {
                // Opaque: the repair family checks the implications; the
                // state resyncs from the observed post-state so the
                // following records stay aligned.
                if let Some(rec) = observed.get(i) {
                    if let Some(ps) = rec.poststate {
                        st.sb[18] = (ps & 0xFF) as u8;
                        st.sb[19] = (ps >> 8) as u8;
                    }
                }
                RefRec {
                    op: "repair",
                    rc: 0,
                    state: sb_state(&st.sb),
                    magic: sb_magic(&st.sb),
                    mounted: st.mounted,
                    sbfnv: sb_fnv(&st.sb),
                    clen: None,
                    cfnv: None,
                    times: None,
                    pre_state,
                    state_dirty: pre_state != 1,
                    magic_bad: sb_magic(&st.sb) != MX_MAGIC,
                    crashed: st.crashed,
                }
            }
        };
        out.push(r);
    }
    out
}

#[derive(Clone, Debug, Default, PartialEq, Eq, Serialize, Deserialize)]
pub struct DcChecks {
    pub state: bool,
    pub fsck: bool,
    pub repair: bool,
    pub data: bool,
    pub times: bool,
    pub meta: bool,
    pub replay: bool,
}

#[derive(Clone, Debug, Serialize)]
pub struct DcRun {
    pub checks: DcChecks,
    pub passed: bool,
    pub failure_signature: Option<String>,
    pub ops: usize,
    pub records: usize,
    #[serde(skip)]
    pub dut: Vec<DcRec>,
    #[serde(skip)]
    pub refs: Vec<RefRec>,
}

/// Differential run: the pinned lifecycle and checker vs the reference.
pub fn run_dc(case: &DcCase, mode: DcMut) -> Result<DcRun, String> {
    if !case.in_support() {
        return Err("dirty_cycle case out of support".into());
    }
    let exe = exe(mode)?;
    let base = dc_base_image()?;
    let sb = base_sb()?;
    let work = work_dir()?;
    let script = render_script(case);
    let mut outs = Vec::new();
    let mut duts = Vec::new();
    for run in 0..2 {
        let img = work.join(format!("img{run}.minix"));
        std::fs::copy(&base, &img).map_err(|e| format!("copy base: {e}"))?;
        let out = run_script(exe, &script, &img)?;
        let text = String::from_utf8_lossy(&out);
        if text.contains("E proto") || text.contains("E img") {
            return Err("dirty_cycle harness protocol error".into());
        }
        duts.push(parse_output(&text)?);
        outs.push(out);
    }
    let replay = outs[0] == outs[1];
    let dut = duts.remove(0);
    let refs = ref_replay(case, &sb, &dut);
    let checks = compute_checks(&dut, &refs, replay);
    let order: [(&str, bool); 7] = [
        ("state", checks.state),
        ("fsck", checks.fsck),
        ("repair", checks.repair),
        ("data", checks.data),
        ("times", checks.times),
        ("meta", checks.meta),
        ("replay", checks.replay),
    ];
    let sig = order.iter().find(|(_, ok)| !*ok).map(|(n, _)| format!("dc:{n}"));
    Ok(DcRun {
        checks,
        passed: sig.is_none(),
        failure_signature: sig,
        ops: case.ops.len(),
        records: dut.len(),
        dut,
        refs,
    })
}

fn compute_checks(dut: &[DcRec], refs: &[RefRec], replay: bool) -> DcChecks {
    let mut c = DcChecks { replay, ..Default::default() };
    if dut.len() != refs.len() {
        return c;
    }
    c.state = true;
    c.fsck = true;
    c.repair = true;
    c.data = true;
    c.times = true;
    c.meta = true;
    for (i, (d, r)) in dut.iter().zip(refs.iter()).enumerate() {
        let content_dep = matches!(r.op, "cat" | "stat" | "mk");
        if (d.rc != r.rc && !(r.crashed && content_dep)) || d.mounted != r.mounted {
            c.state = false;
        }
        if r.op != "repair" {
            if d.state != r.state || d.magic != r.magic {
                c.state = false;
            }
        }
        if let Some(mask) = d.mask {
            if (mask & FSCK_F_STATE != 0) != r.state_dirty || (mask & FSCK_F_MAGIC != 0) != r.magic_bad {
                c.fsck = false;
            }
        } else if r.op == "fsck" || r.op == "repair" {
            c.fsck = false;
        }
        if r.op == "repair" {
            let ok = match d.reprc {
                Some(0) => d.poststate == Some(1),
                Some(1) => d.poststate == Some(1) && d.postmask == Some(0),
                Some(4) | Some(8) => d.poststate == Some(r.pre_state),
                _ => false,
            };
            if !ok {
                c.repair = false;
            }
        }
        if !r.crashed {
            if d.clen != r.clen || d.cfnv != r.cfnv {
                c.data = false;
            }
            if d.times != r.times {
                c.times = false;
            }
        }
        if d.sbfnv != r.sbfnv {
            c.meta = false;
        }
        let _ = i;
    }
    c
}

/// A field-by-field mismatch report (test failures and evidence).
pub fn diff_report(case: &DcCase) -> Result<String, String> {
    let run = run_dc(case, DcMut::Clean)?;
    let mut rep = String::new();
    if run.dut.len() != run.refs.len() {
        rep.push_str(&format!("records: {} vs {}\n", run.dut.len(), run.refs.len()));
    }
    for (i, (d, r)) in run.dut.iter().zip(run.refs.iter()).enumerate() {
        let mut line = |what: &str, cd: String, rd: String| {
            rep.push_str(&format!("rec[{i}] {} {what}: C={cd} ref={rd}\n", r.op));
        };
        if d.rc != r.rc || d.mounted != r.mounted || (r.op != "repair" && (d.state != r.state || d.magic != r.magic)) {
            line(
                "state",
                format!("rc={} state={} magic={} mounted={}", d.rc, d.state, d.magic, d.mounted),
                format!("rc={} state={} magic={} mounted={}", r.rc, r.state, r.magic, r.mounted),
            );
        }
        if let Some(mask) = d.mask {
            if (mask & FSCK_F_STATE != 0) != r.state_dirty || (mask & FSCK_F_MAGIC != 0) != r.magic_bad {
                line(
                    "fsck",
                    format!("mask={mask:#x}"),
                    format!("dirty={} badmagic={}", r.state_dirty, r.magic_bad),
                );
            }
        }
        if r.op == "repair" {
            line(
                "repair",
                format!("reprc={:?} post={:?}/{:?}", d.reprc, d.poststate, d.postmask),
                format!("pre_state={} (implications)", r.pre_state),
            );
        }
        if d.clen != r.clen || d.cfnv != r.cfnv {
            line(
                "data",
                format!("{:?}/{:?}", d.clen, d.cfnv),
                format!("{:?}/{:?}", r.clen, r.cfnv),
            );
        }
        if d.times != r.times {
            line("times", format!("{:?}", d.times), format!("{:?}", r.times));
        }
        if d.sbfnv != r.sbfnv {
            line("meta", format!("{:016x}", d.sbfnv), format!("{:016x}", r.sbfnv));
        }
        if rep.len() > 12000 {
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
/// (the dirty mark dropped).
pub fn run_dc_clean(case: &DcCase, mutate: bool) -> Result<DcRun, String> {
    run_dc(case, if mutate { DcMut::NoMarkDirty } else { DcMut::Clean })
}

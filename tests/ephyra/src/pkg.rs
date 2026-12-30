//! P4.7 `/bin/pkg` slice (A2-1130, ROCK-P2). Compiles the **real**
//! `apps/maux/pkg.c` from the read-only A2-1114 tree (`c6956ef`) with the
//! host gcc (the same `#define main pkg_main` trick as
//! `pkg_host_test.c`) and drives its static-repo side:
//!
//! * `read_index_path`: comment/`#pkg-repo` handling, exactly-6-field
//!   split, `is_safe_name`/`is_safe_relpath` gates, digit sizes, 64-char
//!   SHA-256 fields, whole-file fail-closed on any malformed line;
//! * `load_cached_all`: contiguous `repo0.txt..repoN.txt` merge, origin
//!   sidecar per file, unparseable cache files skipped;
//! * `cmd_upgrade`: `installed.txt` (`name|version|sha256`) selection --
//!   "already current" when version and SHA match the merged entry,
//!   otherwise install from the entry's origin -- with the fail-closed
//!   size + SHA-256 verify, atomic temp+rename, lowercase target, and
//!   the `track_upsert` database rewrite.
//!
//! The Rust side transcribes the same contract and predicts every
//! parse result, the merge order, the upgrade rc, the final DB lines and
//! the final bindir contents. Named mutations patch a temp copy of
//! `pkg.c`: `NoVerify` disables the checksum branch (corrupt payloads
//! install), `NoTrack` skips the database update after a success.

use crate::case::PkgCase;
use crate::sha256::sha256_hex;
use serde::{Deserialize, Serialize};
use std::collections::BTreeMap;
use std::io::Write;
use std::path::{Path, PathBuf};
use std::process::{Command, Stdio};
use std::sync::OnceLock;

pub const PKG_ERR: i32 = 1;

#[derive(Clone, Copy, PartialEq, Eq, Debug, Serialize, Deserialize)]
pub enum PkgMode {
    Clean,
    /// The SHA-256 verify branch is disabled (`if (strcmp(hex, e->sha)
    /// != 0)` -> `if (0)`).
    NoVerify,
    /// `track_upsert` is skipped after a successful install.
    NoTrack,
}

pub const PKG_REV: &str = "89c266b045a59eead9b14d6de6cf21fec3fb6103";
fn pkg_files() -> Vec<crate::pin_tree::PinFile<'static>> {
    use crate::pin_tree::PinFile;
    vec![
        PinFile { rel: "apps/maux/pkg.c", sha: "6461fff32ed1ddcd230cd9954f4e07158cbfc1f524a76399fb5b55ca8ba1632b" },
        // A2-2670: pkg.c's local includes, so the forced git-object
        // fallback (CI) materializes a compilable tree.
        PinFile { rel: "apps/maux/lanfmt.h", sha: "9c5d189b3ba6e2d7bc0eea8a7234bf644213a84bc72d6229374ed1709c9f5636" },
        PinFile { rel: "apps/maux/ksockcli.h", sha: "c97b670d1df9cc5958d41af94472f812a3103253dffd8001823d8bfd69e0436f" },
        PinFile { rel: "os/maux/netd/netd_ipc.h", sha: "bdcd1b53301cd8460bab2062f540116bcd3c5eede7a07a66c8ea3c7845da5d02" },
        PinFile { rel: "os/maux/netd/ipv4_core.h", sha: "6dc1a6fe7dc209775ca4fe669e6126c4355212a0053abd25d6db5c0e5f7e6436" },
        PinFile { rel: "os/maux/netd/vjhc.h", sha: "155885dd3d55553912b98f5c608c19225ee7ecdc97593f820bfd2d769f171ee7" },
    ]
}
pub fn pkg_tree() -> Result<PathBuf, String> {
    let mut cands = Vec::new();
    if let Ok(p) = std::env::var("A2_PKG_TREE") { cands.push(PathBuf::from(p)); }
    let root = crate::driver::root();
    if let Some(parent) = root.parent() { cands.push(parent.join("a2-1114")); }
    cands.push(root);
    crate::pin_tree::resolve_pinned_tree(&cands, PKG_REV, &pkg_files())
}
pub fn pkg_pins(tree: &Path) -> Vec<(&'static str, bool)> {
    vec![
        ("apps/maux/pkg.c sha", crate::sha256::sha256_hex(&std::fs::read(tree.join("apps/maux/pkg.c")).unwrap_or_default()) == "6461fff32ed1ddcd230cd9954f4e07158cbfc1f524a76399fb5b55ca8ba1632b"),
    ]
}
pub fn pkg_c_path() -> Result<PathBuf, String> {
    if let Ok(p) = std::env::var("A2_PKG_C") {
        let p = PathBuf::from(p);
        if p.exists() { return Ok(p); }
        return Err(format!("A2_PKG_C={} does not exist", p.display()));
    }
    Ok(pkg_tree()?.join("apps/maux/pkg.c"))
}

const HARNESS_C: &str = r##"
#define _XOPEN_SOURCE 700
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <dirent.h>

#define main pkg_main
#include "pkg.c"
#undef main

static char cleanup_root[512];

static void cleanup_rm(const char *path)
{
    struct stat st;
    if (lstat(path, &st) != 0)
        return;
    if (S_ISDIR(st.st_mode)) {
        DIR *d = opendir(path);
        if (d) {
            struct dirent *de;
            while ((de = readdir(d)) != NULL) {
                char child[2048];
                if (strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0)
                    continue;
                snprintf(child, sizeof child, "%s/%s", path, de->d_name);
                cleanup_rm(child);
            }
            closedir(d);
        }
        rmdir(path);
    } else {
        unlink(path);
    }
}

static void cleanup_root_dir(void)
{
    if (cleanup_root[0])
        cleanup_rm(cleanup_root);
}

static int hv(int c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static long unhex(const char *s, unsigned char *out, size_t cap)
{
    size_t n = 0;
    while (*s == ' ' || *s == '\t')
        s++;
    while (s[0] && s[1]) {
        int a = hv(s[0]), b = hv(s[1]);
        if (a < 0 || b < 0 || n >= cap)
            return -1;
        out[n++] = (unsigned char)((a << 4) | b);
        s += 2;
    }
    while (*s == '\n' || *s == '\r' || *s == ' ' || *s == '\t')
        s++;
    if (s[0])
        return -1;
    return (long)n;
}

static void phex(const char *tag, const unsigned char *p, size_t n)
{
    size_t i;
    printf("%s ", tag);
    for (i = 0; i < n; i++)
        printf("%02x", p[i]);
    printf("\n");
}

static void mkdir_p(const char *path)
{
    char buf[4096];
    size_t i;
    snprintf(buf, sizeof buf, "%s", path);
    for (i = 1; buf[i]; i++) {
        if (buf[i] == '/') {
            buf[i] = '\0';
            (void)mkdir(buf, 0755);
            buf[i] = '/';
        }
    }
    (void)mkdir(buf, 0755);
}

static int write_blob(const char *path, const unsigned char *data, size_t n)
{
    FILE *f = fopen(path, "wb");
    if (!f)
        return -1;
    if (n && fwrite(data, 1, n, f) != n) {
        fclose(f);
        return -1;
    }
    return fclose(f) == 0 ? 0 : -1;
}

static void emit_entry(const char *tag, const struct pkg_entry *e)
{
    printf("%s ", tag);
    for (size_t i = 0; i < strlen(e->name); i++) printf("%02x", (unsigned char)e->name[i]);
    printf(" ");
    for (size_t i = 0; i < strlen(e->version); i++) printf("%02x", (unsigned char)e->version[i]);
    printf(" %ld %s ", e->size, e->sha);
    for (size_t i = 0; i < strlen(e->relpath); i++) printf("%02x", (unsigned char)e->relpath[i]);
    printf(" ");
    for (size_t i = 0; i < strlen(e->summary); i++) printf("%02x", (unsigned char)e->summary[i]);
    printf(" ");
    if (e->origin) {
        for (size_t i = 0; i < strlen(e->origin); i++) printf("%02x", (unsigned char)e->origin[i]);
    } else {
        printf("-");
    }
    printf("\n");
}

static int cmp_names(const void *a, const void *b)
{
    return strcmp(*(const char *const *)a, *(const char *const *)b);
}

int main(void)
{
    static char line[65536];
    static unsigned char bufa[4096], bufb[8192];
    char root[512], cache[640], origd[640], bindir[640], dbdir[640], legacy[640], repos[640];
    char path[2048], err[256];
    char labels[8][32];
    int norigins = 0, nrepos = 0, ninst = 0, nprior = 0, i, k, j;

    if (!fgets(line, sizeof line, stdin))
        return 2;
    if (sscanf(line, "O %d", &norigins) != 1 || norigins < 0 || norigins > 8)
        return 2;
    snprintf(root, sizeof root, "/tmp/a2ephyra-pkg-XXXXXX");
    if (!mkdtemp(root))
        return 2;
    snprintf(cleanup_root, sizeof cleanup_root, "%s", root);
    atexit(cleanup_root_dir);
    snprintf(cache, sizeof cache, "%s/cache", root);
    snprintf(origd, sizeof origd, "%s/origins", root);
    snprintf(bindir, sizeof bindir, "%s/bin", root);
    snprintf(dbdir, sizeof dbdir, "%s/db", root);
    snprintf(legacy, sizeof legacy, "%s/legacy", root);
    snprintf(repos, sizeof repos, "%s/repos", root);
    mkdir_p(cache);
    mkdir_p(origd);
    mkdir_p(bindir);
    mkdir_p(dbdir);
    mkdir_p(legacy);
    phex("TMP", (const unsigned char *)root, strlen(root));
    write_blob(repos, (const unsigned char *)"", 0);

    for (i = 0; i < norigins; i++) {
        int nfiles = 0;
        if (!fgets(line, sizeof line, stdin))
            return 2;
        if (sscanf(line, "OF %31s %d", labels[i], &nfiles) != 2 || nfiles < 0 || nfiles > 8)
            return 2;
        for (k = 0; k < nfiles; k++) {
            char *sp;
            long rl, dl;
            if (!fgets(line, sizeof line, stdin))
                return 2;
            if (strncmp(line, "P ", 2))
                return 2;
            sp = strchr(line + 2, ' ');
            if (!sp)
                return 2;
            *sp = '\0';
            rl = unhex(line + 2, bufa, sizeof bufa - 1);
            if (rl < 0)
                return 2;
            bufa[rl] = '\0';
            dl = unhex(sp + 1, bufb, sizeof bufb);
            if (dl < 0)
                return 2;
            snprintf(path, sizeof path, "%s/%s/%s", origd, labels[i], (char *)bufa);
            {
                /* mkdir -p of the parent directory */
                char pdir[2048], *slash = strrchr(path, '/');
                if (slash) {
                    size_t n = (size_t)(slash - path);
                    memcpy(pdir, path, n);
                    pdir[n] = '\0';
                    mkdir_p(pdir);
                }
            }
            if (write_blob(path, bufb, (size_t)dl) != 0)
                return 2;
        }
    }

    if (!fgets(line, sizeof line, stdin))
        return 2;
    if (sscanf(line, "R %d", &nrepos) != 1 || nrepos < 0 || nrepos > 8)
        return 2;
    for (i = 0; i < nrepos; i++) {
        char lab[64] = "-";
        int nlines = 0;
        FILE *f;
        if (!fgets(line, sizeof line, stdin))
            return 2;
        if (sscanf(line, "RF %63s %d", lab, &nlines) != 2 || nlines < 0 || nlines > 32)
            return 2;
        snprintf(path, sizeof path, "%s/repo%d.txt", cache, i);
        f = fopen(path, "w");
        if (!f)
            return 2;
        if (strcmp(lab, "-") != 0)
            fprintf(f, "#pkg-repo %s/origins/%s\n", root, lab);
        for (k = 0; k < nlines; k++) {
            long ll;
            if (!fgets(line, sizeof line, stdin))
                return 2;
            if (strncmp(line, "L ", 2))
                return 2;
            ll = unhex(line + 2, bufa, sizeof bufa);
            if (ll < 0)
                return 2;
            fwrite(bufa, 1, (size_t)ll, f);
            fputc('\n', f);
        }
        fclose(f);
    }

    if (!fgets(line, sizeof line, stdin))
        return 2;
    if (sscanf(line, "I %d", &ninst) != 1 || ninst < 0 || ninst > 32)
        return 2;
    snprintf(path, sizeof path, "%s/installed.txt", dbdir);
    {
        FILE *f = fopen(path, "w");
        if (!f)
            return 2;
        for (k = 0; k < ninst; k++) {
            long ll;
            if (!fgets(line, sizeof line, stdin))
                return 2;
            if (strncmp(line, "D ", 2))
                return 2;
            ll = unhex(line + 2, bufa, sizeof bufa);
            if (ll < 0)
                return 2;
            fwrite(bufa, 1, (size_t)ll, f);
            fputc('\n', f);
        }
        fclose(f);
    }

    if (!fgets(line, sizeof line, stdin))
        return 2;
    if (sscanf(line, "B %d", &nprior) != 1 || nprior < 0 || nprior > 8)
        return 2;
    for (k = 0; k < nprior; k++) {
        char *sp;
        long nl, cl;
        if (!fgets(line, sizeof line, stdin))
            return 2;
        if (strncmp(line, "BF ", 3))
            return 2;
        sp = strchr(line + 3, ' ');
        if (!sp)
            return 2;
        *sp = '\0';
        nl = unhex(line + 3, bufa, sizeof bufa - 1);
        if (nl < 0)
            return 2;
        bufa[nl] = '\0';
        cl = unhex(sp + 1, bufb, sizeof bufb);
        if (cl < 0)
            return 2;
        snprintf(path, sizeof path, "%s/%s", bindir, (char *)bufa);
        if (write_blob(path, bufb, (size_t)cl) != 0)
            return 2;
    }

    pkg_cache_dir = cache;
    {
        static char dbfile[640];
        snprintf(dbfile, sizeof dbfile, "%s/db/installed.txt", root);
        pkg_db_file = dbfile;
    }
    pkg_repos_file = repos;
    pkg_legacy_repo = legacy;

    /* Per-cache-file parse (read_index_path directly). */
    for (i = 0; i < nrepos; i++) {
        int n = 0;
        struct pkg_entry *e;
        err[0] = '\0';
        snprintf(path, sizeof path, "%s/repo%d.txt", cache, i);
        e = read_index_path(path, &n, err, sizeof err);
        if (!e && err[0]) {
            printf("P %d ERR ", i);
            for (size_t m = 0; m < strlen(err); m++)
                printf("%02x", (unsigned char)err[m]);
            printf("\n");
        } else {
            printf("P %d OK %d\n", i, n);
            for (j = 0; j < n; j++)
                emit_entry("PE", &e[j]);
        }
        free_entries(e, n);
    }

    /* Merge all cached files (load_cached_all). */
    {
        int n = 0, files = 0;
        struct pkg_entry *e = load_cached_all(&n, &files);
        printf("FILES %d\n", files);
        printf("M %d\n", n);
        for (j = 0; j < n; j++)
            emit_entry("ME", &e[j]);
        free_entries(e, n);
    }

    /* Upgrade from the merged cache (cmd_upgrade). */
    {
        int rc = cmd_upgrade(bindir);
        printf("RC %d\n", rc);
    }

    /* Final installed.txt and bindir. */
    {
        char **lines;
        int n = 0;
        lines = read_lines(pkg_db_file, &n);
        printf("DB %d\n", n);
        for (j = 0; j < n; j++) {
            phex("DL", (const unsigned char *)lines[j], strlen(lines[j]));
            free(lines[j]);
        }
        free(lines);
    }
    {
        DIR *d = opendir(bindir);
        char *names[64];
        int n = 0, m;
        struct dirent *de;
        if (!d)
            return 2;
        while ((de = readdir(d)) != NULL && n < 64) {
            if (de->d_name[0] == '.')
                continue;
            names[n++] = strdup(de->d_name);
        }
        closedir(d);
        qsort(names, (size_t)n, sizeof(char *), cmp_names);
        printf("BIN %d\n", n);
        for (m = 0; m < n; m++) {
            FILE *f;
            unsigned char buf[8192];
            size_t got = 0;
            snprintf(path, sizeof path, "%s/%s", bindir, names[m]);
            f = fopen(path, "rb");
            if (f) {
                got = fread(buf, 1, sizeof buf, f);
                fclose(f);
            }
            printf("BF ");
            for (size_t q = 0; q < strlen(names[m]); q++)
                printf("%02x", (unsigned char)names[m][q]);
            printf(" ");
            for (size_t q = 0; q < got; q++)
                printf("%02x", buf[q]);
            printf("\n");
            free(names[m]);
        }
    }
    return 0;
}
"##;

fn gcc_bin() -> String {
    std::env::var("A2_GCC").unwrap_or_else(|_| "gcc".to_string())
}

fn build_driver(tag: &str, pkg_c: &Path, support_dir: &Path) -> Result<PathBuf, String> {
    let dir = crate::tmp::track_path(std::env::temp_dir().join(format!("a2ephyra-pkgdrv-{}-{tag}", std::process::id())));
    std::fs::create_dir_all(&dir).map_err(|e| format!("pkg dir: {e}"))?;
    let src = dir.join("harness.c");
    std::fs::write(&src, HARNESS_C).map_err(|e| format!("write harness: {e}"))?;
    let exe = dir.join("pkg_driver");
    let out = Command::new(gcc_bin())
        .args(["-std=c99", "-O1", "-Wno-unused-function"])
        .arg("-I")
        .arg(pkg_c.parent().unwrap_or(Path::new(".")))
        .arg("-I")
        .arg(support_dir)
        .arg(&src)
        .arg("-o")
        .arg(&exe)
        .output()
        .map_err(|e| format!("spawn gcc: {e}"))?;
    if !out.status.success() {
        return Err(format!(
            "gcc pkg driver failed: {}",
            String::from_utf8_lossy(&out.stderr).chars().take(1200).collect::<String>()
        ));
    }
    Ok(exe)
}

fn mutated_pkg(pkg_c: &Path, mode: PkgMode) -> Result<PathBuf, String> {
    let text = std::fs::read_to_string(pkg_c)
        .map_err(|e| format!("read {}: {e}", pkg_c.display()))?;
    let (needle, repl) = match mode {
        PkgMode::Clean => return Ok(pkg_c.to_path_buf()),
        PkgMode::NoVerify => (
            "if (strcmp(hex, e->sha) != 0) {",
            "if (0) {",
        ),
        PkgMode::NoTrack => (
            "if (r == PKG_OK)\n        track_upsert(e->name, e->version, e->sha);",
            "if (r == PKG_OK)\n        ;",
        ),
    };
    if text.matches(needle).count() != 1 {
        return Err(format!(
            "mutation site: expected exactly one `{needle}`, found {}",
            text.matches(needle).count()
        ));
    }
    let patched = text.replace(needle, repl);
    let dir = crate::tmp::track_path(std::env::temp_dir().join(format!(
        "a2ephyra-pkg-mut-{}-{mode:?}",
        std::process::id()
    )));
    std::fs::create_dir_all(&dir).map_err(|e| format!("mut dir: {e}"))?;
    let out = dir.join("pkg.c");
    std::fs::write(&out, patched).map_err(|e| format!("write patched pkg.c: {e}"))?;
    Ok(out)
}

fn exe(mode: PkgMode) -> Result<&'static PathBuf, String> {
    static CLEAN: OnceLock<Result<PathBuf, String>> = OnceLock::new();
    static NOVERIFY: OnceLock<Result<PathBuf, String>> = OnceLock::new();
    static NOTRACK: OnceLock<Result<PathBuf, String>> = OnceLock::new();
    let cell = match mode {
        PkgMode::Clean => &CLEAN,
        PkgMode::NoVerify => &NOVERIFY,
        PkgMode::NoTrack => &NOTRACK,
    };
    cell.get_or_init(|| {
        let orig = pkg_c_path()?;
        let support = orig.parent().unwrap_or(Path::new(".")).to_path_buf();
        let pkg_c = mutated_pkg(&orig, mode)?;
        build_driver(&format!("{mode:?}"), &pkg_c, &support)
    })
    .as_ref()
    .map_err(|e| e.clone())
}

// ---- the transcribed contract ----------------------------------------

#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct PkgEntry {
    pub name: String,
    pub version: String,
    pub size: u64,
    pub sha: String,
    pub relpath: String,
    pub summary: String,
    /// Origin repo (rendered path) or the scheme-less label used for
    /// comparison against the driver's tmp root.
    pub origin: Option<String>,
}

fn split_fields(line: &str) -> Option<[&str; 6]> {
    let parts: Vec<&str> = line.splitn(6, '|').collect();
    if parts.len() != 6 || parts[5].contains('|') {
        return None;
    }
    Some([parts[0], parts[1], parts[2], parts[3], parts[4], parts[5]])
}

fn is_safe_name(n: &str) -> bool {
    let b = n.as_bytes();
    !b.is_empty()
        && b.len() <= 64
        && b.iter().all(|c| {
            c.is_ascii_alphanumeric() || *c == b'.' || *c == b'_' || *c == b'-'
        })
}

fn is_safe_relpath(p: &str) -> bool {
    let b = p.as_bytes();
    !b.is_empty()
        && b.len() <= 256
        && b[0] != b'/'
        && b.iter().all(|c| {
            c.is_ascii_alphanumeric()
                || *c == b'.'
                || *c == b'_'
                || *c == b'-'
                || *c == b'/'
        })
        && !p.contains("..")
}

fn is_prodos_name(n: &str) -> bool {
    let b = n.as_bytes();
    if b.is_empty() || b.len() > 15 {
        return false;
    }
    if !(b[0].is_ascii_alphabetic()) {
        return false;
    }
    b[1..]
        .iter()
        .all(|c| c.is_ascii_alphanumeric() || *c == b'.')
}

fn lower_name(inp: &str) -> String {
    inp.chars()
        .map(|c| if c.is_ascii_uppercase() { c.to_ascii_lowercase() } else { c })
        .collect()
}

fn parse_size(s: &str) -> Option<u64> {
    if s.is_empty() || !s.bytes().all(|c| c.is_ascii_digit()) {
        return None;
    }
    s.parse::<u64>().ok()
}

/// `read_index_path` on already-rendered lines; `tmp` is the driver's
/// temp root (used only to render the expected origin path).
pub fn parse_index(lines: &[String]) -> Result<Vec<PkgEntry>, String> {
    let mut ents = Vec::new();
    let mut origin: Option<String> = None;
    for line in lines {
        if line.is_empty() {
            continue;
        }
        if line.starts_with('#') {
            if let Some(o) = line.strip_prefix("#pkg-repo ") {
                let m = o.len().min(255);
                origin = Some(o[..m].to_string());
            }
            continue;
        }
        let f = split_fields(line).ok_or_else(|| "malformed index line".to_string())?;
        if !is_safe_name(f[0]) || !is_safe_relpath(f[4]) {
            return Err("unsafe name/path in index".into());
        }
        let size = parse_size(f[2]).ok_or_else(|| "bad size/sha256 in index".to_string())?;
        if f[3].len() != 64 {
            return Err("bad size/sha256 in index".into());
        }
        ents.push(PkgEntry {
            name: f[0].to_string(),
            version: f[1].to_string(),
            size,
            sha: f[3].to_string(),
            relpath: f[4].to_string(),
            summary: f[5].to_string(),
            origin: origin.clone(),
        });
    }
    Ok(ents)
}

pub fn read_lines_model(lines: &[String]) -> Vec<String> {
    lines
        .iter()
        .map(|l| l.trim_end_matches('\r').to_string())
        .filter(|l| !l.is_empty())
        .collect()
}

pub struct PkgModel {
    pub parses: Vec<Result<Vec<PkgEntry>, String>>,
    pub files: usize,
    pub merged: Vec<PkgEntry>,
    pub rc: i32,
    pub db: Vec<String>,
    pub bin: BTreeMap<String, Vec<u8>>,
}

pub fn model(case: &PkgCase, tmp: &str) -> PkgModel {
    let parses: Vec<Result<Vec<PkgEntry>, String>> = case
        .repos
        .iter()
        .map(|r| {
            let mut lines = Vec::new();
            if let Some(label) = &r.origin {
                lines.push(format!("#pkg-repo {tmp}/origins/{label}"));
            }
            lines.extend(r.lines.iter().cloned());
            parse_index(&lines)
        })
        .collect();
    let mut merged: Vec<PkgEntry> = Vec::new();
    for p in &parses {
        if let Ok(ents) = p {
            merged.extend(ents.iter().cloned());
        }
    }
    let mut db = read_lines_model(&case.installed);
    let mut bin: BTreeMap<String, Vec<u8>> = BTreeMap::new();
    for (name, content) in &case.prior {
        bin.insert(name.clone(), content.clone());
    }
    let mut rc = 0;
    if case.repos.is_empty() {
        return PkgModel { parses, files: 0, merged, rc: PKG_ERR, db, bin };
    }
    let snapshot = db.clone();
    for line in &snapshot {
        let Some(p1) = line.find('|') else { continue };
        let rest = &line[p1 + 1..];
        let Some(p2) = rest.find('|') else { continue };
        let name = &line[..p1];
        let version = &rest[..p2];
        let sha = &rest[p2 + 1..];
        if sha.len() != 64 {
            continue;
        }
        let Some(entry) = merged.iter().find(|e| e.name == name) else { continue };
        if entry.sha == sha && entry.version == version {
            continue;
        }
        // install_found + install_entry
        let mut ok = false;
        if is_prodos_name(name) {
            if let Some(origin) = &entry.origin {
                // Origin is the rendered path; the case stores labels, so
                // match by suffix `<tmp>/origins/<label>`.
                let label = origin
                    .strip_prefix(&format!("{tmp}/origins/"))
                    .map(|s| s.to_string());
                if let Some(label) = label {
                    if let Some(o) = case.origins.iter().find(|o| o.label == label) {
                        if let Some((_, payload)) = o.files.iter().rev().find(|(rel, _)| rel == &entry.relpath) {
                            if payload.len() as u64 == entry.size && sha256_hex(payload) == entry.sha {
                                ok = true;
                                bin.insert(lower_name(name), payload.clone());
                                db.retain(|l| !(l.starts_with(name) && l.as_bytes().get(name.len()) == Some(&b'|')));
                                db.push(format!("{}|{}|{}", entry.name, entry.version, entry.sha));
                            }
                        }
                    }
                }
            }
        }
        if !ok {
            rc = PKG_ERR;
        }
    }
    PkgModel { parses, files: case.repos.len(), merged, rc, db, bin }
}

// ---- driver I/O --------------------------------------------------------

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct DriverEntry {
    pub name: String,
    pub version: String,
    pub size: u64,
    pub sha: String,
    pub relpath: String,
    pub summary: String,
    pub origin: Option<String>,
}

fn hex_bytes(s: &str) -> Result<Vec<u8>, String> {
    if s.len() % 2 != 0 {
        return Err(format!("odd hex: {s}"));
    }
    let mut out = Vec::with_capacity(s.len() / 2);
    for i in (0..s.len()).step_by(2) {
        out.push(u8::from_str_radix(&s[i..i + 2], 16).map_err(|e| e.to_string())?);
    }
    Ok(out)
}

fn hex_str(b: &[u8]) -> String {
    let mut s = String::with_capacity(b.len() * 2);
    for c in b {
        s.push_str(&format!("{c:02x}"));
    }
    s
}

#[derive(Clone, Debug, Default)]
pub struct DriverOut {
    pub tmp: String,
    pub parses: Vec<Result<Vec<DriverEntry>, String>>,
    pub files: usize,
    pub merged: Vec<DriverEntry>,
    pub rc: i32,
    pub db: Vec<String>,
    pub bin: BTreeMap<String, Vec<u8>>,
}

fn parse_entry_fields(it: &mut std::str::Split<'_, char>) -> Option<DriverEntry> {
    let name = hex_bytes(&it.next()?).ok()?;
    let version = hex_bytes(&it.next()?).ok()?;
    let size: u64 = it.next()?.parse().ok()?;
    let sha = it.next()?.to_string();
    let relpath = hex_bytes(&it.next()?).ok()?;
    let summary = hex_bytes(&it.next()?).ok()?;
    let org = it.next()?;
    let origin = if org == "-" {
        None
    } else {
        Some(String::from_utf8(hex_bytes(org).ok()?).ok()?)
    };
    Some(DriverEntry {
        name: String::from_utf8(name).ok()?,
        version: String::from_utf8(version).ok()?,
        size,
        sha,
        relpath: String::from_utf8(relpath).ok()?,
        summary: String::from_utf8(summary).ok()?,
        origin,
    })
}

fn parse_driver(out: &str) -> Result<DriverOut, String> {
    let mut d = DriverOut::default();
    let mut cur_parse: Option<Result<Vec<DriverEntry>, String>> = None;
    for l in out.lines() {
        let mut it = l.split(' ');
        let Some(tag) = it.next() else { continue };
        match tag {
            "TMP" => d.tmp = String::from_utf8_lossy(&hex_bytes(it.next().ok_or("TMP hex")?)?).to_string(),
            "P" => {
                if let Some(p) = cur_parse.take() {
                    d.parses.push(p);
                }
                let _idx: usize = it.next().ok_or("P idx")?.parse().map_err(|e: std::num::ParseIntError| e.to_string())?;
                let status = it.next().ok_or("P status")?;
                if status == "ERR" {
                    let msg = String::from_utf8_lossy(&hex_bytes(it.next().ok_or("P msg")?)?).to_string();
                    cur_parse = Some(Err(msg));
                } else {
                    cur_parse = Some(Ok(Vec::new()));
                }
            }
            "PE" | "ME" => {
                let e = parse_entry_fields(&mut it).ok_or("entry fields")?;
                if tag == "PE" {
                    if let Some(Ok(v)) = cur_parse.as_mut() {
                        v.push(e);
                    }
                } else {
                    d.merged.push(e);
                }
            }
            "FILES" => d.files = it.next().ok_or("FILES")?.parse().map_err(|e: std::num::ParseIntError| e.to_string())?,
            "M" => {
                let _n: usize = it.next().ok_or("M")?.parse().map_err(|e: std::num::ParseIntError| e.to_string())?;
            }
            "RC" => d.rc = it.next().ok_or("RC")?.parse().map_err(|e: std::num::ParseIntError| e.to_string())?,
            "DB" => {
                let _n: usize = it.next().ok_or("DB")?.parse().map_err(|e: std::num::ParseIntError| e.to_string())?;
            }
            "DL" => {
                let raw = hex_bytes(it.next().ok_or("DL")?).map_err(|e| e.to_string())?;
                d.db.push(String::from_utf8_lossy(&raw).to_string());
            }
            "BIN" => {
                let _n: usize = it.next().ok_or("BIN")?.parse().map_err(|e: std::num::ParseIntError| e.to_string())?;
            }
            "BF" => {
                let name = String::from_utf8_lossy(&hex_bytes(it.next().ok_or("BF name")?).map_err(|e| e.to_string())?).to_string();
                let content = hex_bytes(it.next().ok_or("BF data")?).map_err(|e| e.to_string())?;
                d.bin.insert(name, content);
            }
            _ => {}
        }
    }
    if let Some(p) = cur_parse.take() {
        d.parses.push(p);
    }
    Ok(d)
}

fn fixture(case: &PkgCase) -> String {
    let mut s = String::new();
    s.push_str(&format!("O {}\n", case.origins.len()));
    for o in &case.origins {
        s.push_str(&format!("OF {} {}\n", o.label, o.files.len()));
        for (rel, data) in &o.files {
            s.push_str(&format!("P {} {}\n", hex_str(rel.as_bytes()), hex_str(data)));
        }
    }
    s.push_str(&format!("R {}\n", case.repos.len()));
    for r in &case.repos {
        s.push_str(&format!(
            "RF {} {}\n",
            r.origin.as_deref().unwrap_or("-"),
            r.lines.len()
        ));
        for line in &r.lines {
            s.push_str(&format!("L {}\n", hex_str(line.as_bytes())));
        }
    }
    s.push_str(&format!("I {}\n", case.installed.len()));
    for line in &case.installed {
        s.push_str(&format!("D {}\n", hex_str(line.as_bytes())));
    }
    s.push_str(&format!("B {}\n", case.prior.len()));
    for (name, data) in &case.prior {
        s.push_str(&format!("BF {} {}\n", hex_str(name.as_bytes()), hex_str(data)));
    }
    s
}

fn run_driver(case: &PkgCase, mode: PkgMode) -> Result<DriverOut, String> {
    let bin = exe(mode).map_err(|e| e.clone())?;
    let mut child = Command::new(bin)
        .stdin(Stdio::piped())
        .stdout(Stdio::piped())
        .stderr(Stdio::piped())
        .spawn()
        .map_err(|e| format!("spawn pkg driver: {e}"))?;
    child
        .stdin
        .as_mut()
        .ok_or("no stdin")?
        .write_all(fixture(case).as_bytes())
        .map_err(|e| format!("write driver stdin: {e}"))?;
    let out = child.wait_with_output().map_err(|e| format!("driver wait: {e}"))?;
    if !out.status.success() {
        return Err(format!(
            "pkg driver failed: {}",
            String::from_utf8_lossy(&out.stderr).chars().take(600).collect::<String>()
        ));
    }
    parse_driver(&String::from_utf8_lossy(&out.stdout))
}

fn norm_origin(origin: &Option<String>, tmp: &str) -> Option<String> {
    origin.as_ref().map(|o| {
        o.strip_prefix(&format!("{tmp}/origins/"))
            .map(|s| s.to_string())
            .unwrap_or_else(|| o.clone())
    })
}

fn entry_eq(a: &PkgEntry, b: &DriverEntry, tmp: &str) -> bool {
    a.name == b.name
        && a.version == b.version
        && a.size == b.size
        && a.sha == b.sha
        && a.relpath == b.relpath
        && a.summary == b.summary
        && norm_origin(&a.origin, tmp) == norm_origin(&b.origin, tmp)
}

#[derive(Clone, Debug, Default, Serialize, Deserialize)]
pub struct PkgChecks {
    /// Per cache file: parse ok (with fields) or the exact error message.
    pub parse: bool,
    /// Contiguous repo file count + merged entry list/order/origins.
    pub merge: bool,
    /// `cmd_upgrade` exit status.
    pub rc: bool,
    /// Final `installed.txt` lines after the tracking upserts.
    pub db: bool,
    /// Final bindir file set (+ bytes; `pkg.tmp` must not survive).
    pub bin: bool,
    /// Two identical driver runs agree (modulo the tmp root).
    pub replay_identical: bool,
}

#[derive(Clone, Debug, Serialize, Deserialize)]
pub struct PkgResult {
    pub passed: bool,
    pub failure_signature: Option<String>,
    pub checks: PkgChecks,
    pub rc: i32,
    pub db_len: usize,
    pub bin_files: usize,
}

pub fn run_pkg_mode(case: &PkgCase, mode: PkgMode) -> Result<PkgResult, String> {
    if !case.in_support() {
        return Err("pkg case out of support".into());
    }
    let got = run_driver(case, mode)?;
    let got2 = run_driver(case, mode)?;
    let m = model(case, &got.tmp);

    let parse_ok = got.parses.len() == m.parses.len()
        && got
            .parses
            .iter()
            .zip(m.parses.iter())
            .all(|(g, w)| match (g, w) {
                (Err(ge), Err(we)) => ge == we,
                (Ok(ge), Ok(we)) => {
                    ge.len() == we.len()
                        && ge.iter().zip(we.iter()).all(|(a, b)| entry_eq(b, a, &got.tmp))
                }
                _ => false,
            });
    let merge_ok = got.files == m.files
        && got.merged.len() == m.merged.len()
        && got
            .merged
            .iter()
            .zip(m.merged.iter())
            .all(|(g, w)| entry_eq(w, g, &got.tmp));
    let rc_ok = got.rc == m.rc;
    let db_ok = got.db == m.db;
    let bin_ok = got.bin == m.bin;
    let replay_ok = got.parses.len() == got2.parses.len()
        && got.files == got2.files
        && got.merged.len() == got2.merged.len()
        && got.rc == got2.rc
        && got.db == got2.db
        && got.bin == got2.bin
        && got
            .merged
            .iter()
            .zip(got2.merged.iter())
            .all(|(a, b)| norm_origin(&a.origin, &got.tmp) == norm_origin(&b.origin, &got2.tmp));
    let checks = PkgChecks {
        parse: parse_ok,
        merge: merge_ok,
        rc: rc_ok,
        db: db_ok,
        bin: bin_ok,
        replay_identical: replay_ok,
    };
    let order: [(&'static str, bool); 6] = [
        ("parse", checks.parse),
        ("merge", checks.merge),
        ("rc", checks.rc),
        ("db", checks.db),
        ("bin", checks.bin),
        ("replay", checks.replay_identical),
    ];
    let sig = order
        .iter()
        .find(|(_, ok)| !*ok)
        .map(|(n, _)| format!("pkg:{n}"));
    Ok(PkgResult {
        passed: sig.is_none(),
        failure_signature: sig,
        checks,
        rc: got.rc,
        db_len: got.db.len(),
        bin_files: got.bin.len(),
    })
}

/// `mutate = true` selects the disabled-verify mutation.
pub fn run_pkg(case: &PkgCase, mutate: bool) -> Result<PkgResult, String> {
    run_pkg_mode(case, if mutate { PkgMode::NoVerify } else { PkgMode::Clean })
}

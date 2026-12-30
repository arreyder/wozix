//! A2-1425: shared pinned-tree resolution for ROCK slices.
//!
//! Slices pin production files by SHA-256 and need a *tree* to read them
//! from. The long-standing resolution order is:
//!   1. an explicit `$A2_*_TREE` override,
//!   2. a sibling worktree (`../a2-1399`, ...),
//!   3. the repo root itself,
//! each verified by hashing the probe file.
//!
//! Pruned worktrees break steps 2/3 even though the pinned revision is in
//! the git object database (A2-1417/A2-1423 needed a manual `/tmp` tree
//! for the A2-1399 pty pin). This module adds step 4: find the commit
//! whose copy of the probe file hashes to the pin, `git show` every file
//! the slice reads into a scratch tree, and verify each one before use.
//! Env overrides and sibling precedence are unchanged; a git-extracted
//! tree is verified exactly like a checkout.

use std::path::{Path, PathBuf};
use std::process::Command;
use std::sync::atomic::{AtomicU64, Ordering};

/// One pinned file: a path relative to the tree root and its SHA-256.
#[derive(Clone, Copy)]
pub struct PinFile<'a> {
    pub rel: &'a str,
    pub sha: &'a str,
}

fn sha256_file(p: &Path) -> String {
    crate::sha256::sha256_hex(&std::fs::read(p).unwrap_or_default())
}

fn probe_ok(root: &Path, probe: &PinFile) -> bool {
    sha256_file(&root.join(probe.rel)) == probe.sha
}

/// Probe-all (A2-1599): a candidate tree is accepted only when **every**
/// pinned file exists with its pinned SHA-256. A sibling worktree that
/// drifted on a later file (first file still matching) is rejected in
/// the same step and resolution falls through to git materialization,
/// instead of returning a mixed tree that fails pins only later.
fn probe_all(root: &Path, files: &[PinFile]) -> bool {
    !files.is_empty() && files.iter().all(|f| sha256_file(&root.join(f.rel)) == f.sha)
}

fn git(root: &Path, args: &[&str]) -> Option<Vec<u8>> {
    let out = Command::new("git")
        .arg("-C")
        .arg(root)
        .args(args)
        .output()
        .ok()?;
    if out.status.success() {
        Some(out.stdout)
    } else {
        None
    }
}

/// Host-side fixture store for pinned blobs that are not reachable from
/// the checked-out branch's git history (for example historical pins
/// recorded from unmerged feature branches). The store lives under the
/// test tree and is content-addressed by the same SHA-256 pin; every
/// read is verified before it is accepted, so a missing or corrupt
/// fixture fails closed exactly like a missing git object.
fn fixture_blob(sha: &str) -> Option<Vec<u8>> {
    if sha.len() != 64 {
        return None;
    }
    let path = crate::driver::root()
        .join("tests/ephyra/fixtures/pinned_blobs")
        .join(sha);
    let bytes = std::fs::read(path).ok()?;
    if crate::sha256::sha256_hex(&bytes) == sha {
        Some(bytes)
    } else {
        None
    }
}

/// Resolve one verified blob: prefer repository git history, then the
/// content-addressed test fixture store.
fn verified_blob(root: &Path, probe: &PinFile) -> Option<Vec<u8>> {
    if let Some(commit) = find_commit(root, probe) {
        if let Some(blob) = git(root, &["show", &format!("{commit}:{}", probe.rel)]) {
            if crate::sha256::sha256_hex(&blob) == probe.sha {
                return Some(blob);
            }
        }
    }
    fixture_blob(probe.sha)
}

/// The commit whose copy of `probe.rel` hashes to `probe.sha`, scanning
/// the commits that touched the path (bounded by that path's history).
fn find_commit(root: &Path, probe: &PinFile) -> Option<String> {
    let log = git(root, &["log", "--all", "--format=%H", "--", probe.rel])?;
    for line in String::from_utf8_lossy(&log).lines() {
        let c = line.trim();
        if c.is_empty() {
            continue;
        }
        if let Some(blob) = git(root, &["show", &format!("{c}:{}", probe.rel)]) {
            if crate::sha256::sha256_hex(&blob) == probe.sha {
                return Some(c.to_string());
            }
        }
    }
    None
}

/// Extract `files` at the matching commit into a scratch tree keyed by the
/// probe SHA and verify every file. Reuses an existing complete extraction.
pub fn git_tree_for(root: &Path, files: &[PinFile]) -> Result<PathBuf, String> {
    let probe = files.first().ok_or_else(|| "pin_tree: no files".to_string())?;
    let dir = crate::tmp::track_path(std::env::temp_dir().join(format!("a2-ephyra-pin-{}-{}", &probe.sha[..16], std::process::id())));
    if probe_ok(&dir, probe) && files.iter().all(|f| sha256_file(&dir.join(f.rel)) == f.sha) {
        return Ok(dir);
    }
    for f in files {
        let blob = verified_blob(root, f).ok_or_else(|| {
            format!(
                "git history has no commit where {} hashes to {} (and no verified fixture blob)",
                f.rel, f.sha
            )
        })?;
        if crate::sha256::sha256_hex(&blob) != f.sha {
            return Err(format!("{} blob does not match its pin", f.rel));
        }
        let dst = dir.join(f.rel);
        if let Some(parent) = dst.parent() {
            std::fs::create_dir_all(parent).map_err(|e| e.to_string())?;
        }
        if std::fs::read(&dst).unwrap_or_default() == blob {
            continue;
        }
        // Publish atomically: concurrent tests/processes sharing this
        // scratch tree must never observe a torn (truncated) file.
        static PFN: AtomicU64 = AtomicU64::new(0);
        let tmp = dst.with_extension(format!("tmp{}-{}", std::process::id(), PFN.fetch_add(1, Ordering::Relaxed)));
        std::fs::write(&tmp, &blob).map_err(|e| e.to_string())?;
        std::fs::rename(&tmp, &dst).map_err(|e| e.to_string())?;
    }
    Ok(dir)
}
/// A2-1453: forced git-object fallback switch. When
/// `A2_EPHYRA_FORCE_GIT_FALLBACK` is truthy (`1`/`true`/`yes`), every
/// resolve bypasses the env override, sibling worktrees and the repo
/// root, and materializes strictly from the pinned git objects -- the
/// honest pruned-worktree shape, so an incomplete pin list fails loudly
/// instead of silently reading an unpruned checkout.
pub fn force_git_fallback() -> bool {
    std::env::var("A2_EPHYRA_FORCE_GIT_FALLBACK")
        .map(|v| parse_force_flag(&v))
        .unwrap_or(false)
}

/// The documented truthy spellings for the forced-fallback env var.
pub fn parse_force_flag(value: &str) -> bool {
    matches!(value, "1" | "true" | "TRUE" | "yes")
}

/// Resolve with an optional env override: env path, then siblings in
/// order, then the repo root, then the git fallback. `files[0]` is the
/// probe; every candidate must pass it.
pub fn resolve_with(
    env_var: Option<&str>,
    siblings: &[&str],
    files: &[PinFile],
) -> Result<PathBuf, String> {
    let probe = files.first().ok_or_else(|| "pin_tree: no files".to_string())?;
    let root = crate::driver::root();
    if force_git_fallback() {
        return git_tree_for(&root, files)
            .map_err(|e| format!("forced git-object fallback for {}; {e}", probe.rel));
    }
    let mut cands: Vec<PathBuf> = Vec::new();
    if let Some(var) = env_var {
        if let Ok(p) = std::env::var(var) {
            cands.push(PathBuf::from(p));
        }
    }
    if let Some(parent) = root.parent() {
        for s in siblings {
            cands.push(parent.join(s));
        }
    }
    cands.push(root.clone());
    let mut tried = Vec::new();
    for p in cands {
        if probe_all(&p, files) {
            return Ok(p);
        }
        tried.push(p.display().to_string());
    }
    git_tree_for(&root, files).map_err(|e| {
        format!(
            "no pinned tree for {} ({}); {}; set {}",
            probe.rel,
            tried.join(", "),
            e,
            env_var.unwrap_or("A2_*_TREE")
        )
    })
}

/// The common slice shape: `files[0]` is the probe, env override first.
pub fn resolve(env_var: &str, siblings: &[&str], files: &[PinFile]) -> Result<PathBuf, String> {
    resolve_with(Some(env_var), siblings, files)
}

/// Materialize each pinned file from the commit where *that file*
/// hashes to its pin (A2-2898). Some slices pin files whose pinned
/// bytes never co-occur in a single commit (they were pinned from a
/// sibling worktree at its HEAD, cherry-picked piecemeal), so the
/// single-commit `git_tree_for` cannot satisfy them. Per-file
/// materialization keeps the same fail-closed contract: every file
/// is `git show`n from a commit where it hashes exactly to its
/// SHA-256 pin, and verified again before publishing. The scratch
/// dir is keyed by the combined pin hashes.
pub fn materialize_per_file(root: &Path, files: &[PinFile]) -> Result<PathBuf, String> {
    if files.is_empty() {
        return Err("pin_tree: no files".to_string());
    }
    let mut key_src = String::new();
    for f in files {
        key_src.push_str(f.sha);
    }
    let key = &crate::sha256::sha256_hex(key_src.as_bytes())[..16];
    let dir = crate::tmp::track_path(std::env::temp_dir().join(format!("a2-ephyra-pinpf-{key}-{}", std::process::id())));
    if files.iter().all(|f| probe_ok(&dir, f)) {
        return Ok(dir);
    }
    for f in files {
        let blob = verified_blob(root, f).ok_or_else(|| {
            format!(
                "git history has no commit where {} hashes to {} (and no verified fixture blob)",
                f.rel, f.sha
            )
        })?;
        if crate::sha256::sha256_hex(&blob) != f.sha {
            return Err(format!("{} blob does not match its pin", f.rel));
        }
        let dst = dir.join(f.rel);
        if let Some(parent) = dst.parent() {
            std::fs::create_dir_all(parent).map_err(|e| e.to_string())?;
        }
        if std::fs::read(&dst).unwrap_or_default() == blob {
            continue;
        }
        static GTMPN: AtomicU64 = AtomicU64::new(0);
        let tmp = dst.with_extension(format!("tmp{}-{}", std::process::id(), GTMPN.fetch_add(1, Ordering::Relaxed)));
        std::fs::write(&tmp, &blob).map_err(|e| e.to_string())?;
        std::fs::rename(&tmp, &dst).map_err(|e| e.to_string())?;
    }
    Ok(dir)
}

/// Per-file git fallback resolution (A2-2898): env override, then
/// siblings, then the repo root -- each accepted only on probe-all --
/// else per-file git materialization. Under
/// `A2_EPHYRA_FORCE_GIT_FALLBACK` candidates are bypassed entirely.
pub fn resolve_per_file(
    env_var: Option<&str>,
    siblings: &[&str],
    files: &[PinFile],
) -> Result<PathBuf, String> {
    let probe = files.first().ok_or_else(|| "pin_tree: no files".to_string())?;
    let root = crate::driver::root();
    if force_git_fallback() {
        return materialize_per_file(&root, files)
            .map_err(|e| format!("forced git-object fallback for {}; {e}", probe.rel));
    }
    let mut cands: Vec<PathBuf> = Vec::new();
    if let Some(var) = env_var {
        if let Ok(p) = std::env::var(var) {
            cands.push(PathBuf::from(p));
        }
    }
    if let Some(parent) = root.parent() {
        for s in siblings {
            cands.push(parent.join(s));
        }
    }
    cands.push(root.clone());
    let mut tried = Vec::new();
    for p in &cands {
        if probe_all(p, files) {
            return Ok(p.clone());
        }
        tried.push(p.display().to_string());
    }
    materialize_per_file(&root, files).map_err(|e| {
        format!(
            "no pinned tree for {} ({}); {}; set {}",
            probe.rel,
            tried.join(", "),
            e,
            env_var.unwrap_or("A2_*_TREE")
        )
    })
}

fn git_blob(repo: &Path, rev: &str, rel: &str) -> Option<Vec<u8>> {
    git(repo, &["cat-file", "-p", &format!("{rev}:{rel}")])
}

/// Materialize `files` at `rev` from the first repo that has a verified
/// copy of every one, into a scratch tree keyed by the probe SHA. Every
/// file is checked against its pin before anything is published, and each
/// is written through a unique temp file + rename (A2-1420 atomicity), so
/// concurrent readers never observe a torn file. Identical files are left
/// untouched. Repos searched: the worktree, then the main `apple2-lab`.
pub fn materialize_from_git(rev: &str, files: &[PinFile]) -> Result<PathBuf, String> {
    let probe = files.first().ok_or_else(|| "pin_tree: no files".to_string())?;
    let root = crate::driver::root();
    let mut repos: Vec<PathBuf> = vec![root.clone()];
    if let Some(apple) = root.parent().and_then(|p| p.parent()) {
        let main = apple.join("apple2-lab");
        if main.is_dir() {
            repos.push(main);
        }
    }
    let mut last = String::new();
    for repo in &repos {
        let mut contents: Vec<(&str, Vec<u8>)> = Vec::new();
        let mut ok = true;
        for f in files {
            let blob = git_blob(repo, rev, f.rel)
                .filter(|b| crate::sha256::sha256_hex(b) == f.sha)
                .or_else(|| verified_blob(&root, f))
                .or_else(|| fixture_blob(f.sha));
            match blob {
                Some(b) if crate::sha256::sha256_hex(&b) == f.sha => contents.push((f.rel, b)),
                Some(_) => {
                    last = format!("{rev}:{} does not match its pin", f.rel);
                    ok = false;
                    break;
                }
                None => {
                    last = format!("{rev}:{} is not in {}", f.rel, repo.display());
                    ok = false;
                    break;
                }
            }
        }
        if !ok {
            continue;
        }
        let dir = crate::tmp::track_path(std::env::temp_dir().join(format!("a2-ephyra-pin-{}-{}", &probe.sha[..16], std::process::id())));
        static TMPN: AtomicU64 = AtomicU64::new(0);
        for (rel, bytes) in &contents {
            let dest = dir.join(rel);
            if let Some(parent) = dest.parent() {
                std::fs::create_dir_all(parent).map_err(|e| e.to_string())?;
            }
            if std::fs::read(&dest).unwrap_or_default() == *bytes {
                continue;
            }
            let tmp = dest.with_extension(format!(
                "tmp{}-{}",
                std::process::id(),
                TMPN.fetch_add(1, Ordering::Relaxed)
            ));
            std::fs::write(&tmp, bytes).map_err(|e| e.to_string())?;
            std::fs::rename(&tmp, &dest).map_err(|e| e.to_string())?;
        }
        return Ok(dir);
    }
    Err(format!(
        "no git object {rev} with a verified copy ({}); {last}",
        repos
            .iter()
            .map(|p| p.display().to_string())
            .collect::<Vec<_>>()
            .join(", ")
    ))
}

/// Explicit-revision resolution (A2-1419/A2-1420 callers): the first
/// candidate whose probe-all matches wins, else materialize from `rev`.
pub fn resolve_pinned_tree(
    candidates: &[PathBuf],
    rev: &str,
    files: &[PinFile],
) -> Result<PathBuf, String> {
    let probe = files.first().ok_or_else(|| "pin_tree: no files".to_string())?;
    if force_git_fallback() {
        return materialize_from_git(rev, files)
            .map_err(|e| format!("forced git-object fallback for {}; {e}", probe.rel));
    }
    let mut tried = Vec::new();
    for c in candidates {
        if probe_all(c, files) {
            return Ok(c.clone());
        }
        tried.push(c.display().to_string());
    }
    materialize_from_git(rev, files)
        .map_err(|e| format!("no pinned tree (tried {}); {e}", tried.join(", ")))
}

/// The forced counterpart with an explicit switch (unit-testable):
/// ignores every candidate and materializes strictly from git objects.
pub fn resolve_pinned_tree_forced(
    candidates: &[PathBuf],
    rev: &str,
    files: &[PinFile],
) -> Result<PathBuf, String> {
    let probe = files.first().ok_or_else(|| "pin_tree: no files".to_string())?;
    let _ = candidates;
    materialize_from_git(rev, files)
        .map_err(|e| format!("forced git-object fallback for {}; {e}", probe.rel))
}

/// Ensure one built (untracked) artifact at `tree/rel` exists with
/// its pinned SHA-256, rebuilding deterministically via `build` when
/// absent or stale (A2-1910; promoted from ROCK-67 `a2hud_progress`).
/// The rebuild lands in a pid-unique temp file in the destination
/// directory and is rename-published only after its SHA-256 matches
/// `want_sha`; a mismatch fails closed (toolchain or sources drifted)
/// and the temp file is removed. An already-correct artifact is left
/// untouched, so a cached materialization is reused across runs.
pub fn ensure_built_artifact(
    tree: &Path,
    rel: &str,
    want_sha: &str,
    build: fn(&Path, &Path) -> Result<(), String>,
) -> Result<(), String> {
    fn sha_ok(p: &Path, want: &str) -> bool {
        crate::sha256::sha256_hex(&std::fs::read(p).unwrap_or_default()) == want
    }
    let dst = tree.join(rel);
    if sha_ok(&dst, want_sha) {
        return Ok(());
    }
    if let Some(parent) = dst.parent() {
        std::fs::create_dir_all(parent).map_err(|e| e.to_string())?;
    }
    static REBUILD_N: AtomicU64 = AtomicU64::new(0);
    let tmp = dst.with_extension(format!("rebuild{}-{}.tmp", std::process::id(), REBUILD_N.fetch_add(1, Ordering::Relaxed)));
    let _ = std::fs::remove_file(&tmp);
    let built = build(tree, &tmp);
    if let Err(e) = built {
        let _ = std::fs::remove_file(&tmp);
        return Err(e);
    }
    if !sha_ok(&tmp, want_sha) {
        let _ = std::fs::remove_file(&tmp);
        return Err(format!(
            "rebuild of {rel} does not match its pin {want_sha} (toolchain or sources drifted)"
        ));
    }
    std::fs::rename(&tmp, &dst).map_err(|e| e.to_string())
}

#[cfg(test)]
mod tests {
    use super::*;

    // The A2-1399 pty pin (`PT_*` in pty_a2xterm_poll.rs): no sibling
    // checkout exists on this host and the current worktree does not
    // carry it, so only the git fallback can satisfy these.
    const PTY_FILES: &[PinFile] = &[
        PinFile { rel: "sdk/maux/common/net.c", sha: crate::pty_a2xterm_poll::PT_NET_C_SHA },
        PinFile { rel: "sdk/maux/include/net.h", sha: crate::pty_a2xterm_poll::PT_NET_H_SHA },
        PinFile { rel: "apps/maux/a2xterm.c", sha: crate::pty_a2xterm_poll::PT_XTERM_SHA },
        PinFile { rel: "scripts/check-direct-pty.py", sha: crate::pty_a2xterm_poll::PT_CHECK_SHA },
        PinFile { rel: "scripts/build-direct-minix-image.sh", sha: crate::pty_a2xterm_poll::PT_BUILD_SHA },
    ];

    #[test]
    fn git_fallback_resolves_without_env_or_sibling() {
        // `None` skips the env var entirely and `&[]` has no sibling
        // worktrees; the checkout at `driver::root()` does not carry the
        // A2-1399 pin, so this exercises the git object fallback alone.
        let t = resolve_with(None, &[], PTY_FILES).expect("git fallback resolves the A2-1399 pin");
        for f in PTY_FILES {
            assert_eq!(sha256_file(&t.join(f.rel)), f.sha, "{}", f.rel);
        }
    }

    #[test]
    fn git_tree_is_cached_and_verified() {
        let root = crate::driver::root();
        let a = git_tree_for(&root, PTY_FILES).expect("extract");
        let b = git_tree_for(&root, PTY_FILES).expect("cached");
        assert_eq!(a, b);
        assert!(probe_ok(&a, &PTY_FILES[0]));
    }

    // A2-1453: a matching checkout candidate must still be bypassed by
    // the forced resolution (the honest pruned-worktree shape).
    #[test]
    fn forced_resolution_ignores_a_matching_candidate() {
        let root = crate::driver::root();
        let pin = git_tree_for(&root, PTY_FILES).expect("extract");
        let fake = crate::tmp::track_path(std::env::temp_dir().join(format!(
            "a2-ephyra-fake-sibling-{}-{}",
            std::process::id(),
            PTY_FILES[0].sha
        )));
        std::fs::create_dir_all(&fake).expect("fake sibling dir");
        let probe_dst = fake.join(PTY_FILES[0].rel);
        std::fs::create_dir_all(probe_dst.parent().expect("probe parent"))
            .expect("probe parent dir");
        std::fs::copy(pin.join(PTY_FILES[0].rel), &probe_dst).expect("probe copy");
        // The candidate is eligible: its probe file hashes to the pin.
        assert!(probe_ok(&fake, &PTY_FILES[0]), "fake candidate must satisfy the probe");
        let forced = resolve_pinned_tree_forced(
            &[fake.clone()],
            "4d6c3552b18e3b4e5fc6bc1848f0cab656362e2b",
            PTY_FILES,
        )
        .expect("forced resolve from git");
        assert_ne!(forced, fake, "forced mode must bypass the candidate");
        assert!(forced.starts_with(std::env::temp_dir()));
        for f in PTY_FILES {
            assert_eq!(sha256_file(&forced.join(f.rel)), f.sha, "{}", f.rel);
        }
    }

    #[test]
    fn drifted_sibling_falls_back_in_one_step() {
        // A2-1599 probe-all: a candidate whose FIRST pinned file matches
        // but a later file drifted must be rejected in the same step and
        // resolution must fall through to git materialization (never
        // return the mixed tree, which used to fail pins only later).
        let root = crate::driver::root();
        let pin = git_tree_for(&root, PTY_FILES).expect("extract");
        let fake = crate::tmp::track_path(std::env::temp_dir().join(format!(
            "a2-ephyra-drifted-sibling-{}",
            std::process::id()
        )));
        let _ = std::fs::remove_dir_all(&fake);
        for (i, f) in PTY_FILES.iter().enumerate() {
            let dst = fake.join(f.rel);
            std::fs::create_dir_all(dst.parent().expect("parent")).expect("parent dir");
            if i == 0 {
                std::fs::copy(pin.join(f.rel), &dst).expect("probe copy");
            } else if i == 1 {
                std::fs::write(&dst, b"drifted sibling bytes\n").expect("drift write");
            } else {
                std::fs::copy(pin.join(f.rel), &dst).expect("copy");
            }
        }
        assert!(probe_ok(&fake, &PTY_FILES[0]), "probe file alone matches");
        assert!(!probe_all(&fake, PTY_FILES), "probe-all must reject the drifted tree");
        let resolved = resolve_pinned_tree(
            &[fake.clone()],
            "4d6c3552b18e3b4e5fc6bc1848f0cab656362e2b",
            PTY_FILES,
        )
        .expect("one-step fallback to git materialization");
        assert_ne!(resolved, fake, "drifted sibling must not be returned");
        for f in PTY_FILES {
            assert_eq!(sha256_file(&resolved.join(f.rel)), f.sha, "{}", f.rel);
        }
        let _ = std::fs::remove_dir_all(&fake);
    }

    #[test]
    fn forced_switch_parses_env() {
        // Pure flag parsing; the process environment is not mutated
        // (parallel tests must never race on `set_var`).
        for (v, want) in [
            ("1", true), ("true", true), ("TRUE", true), ("yes", true),
            ("0", false), ("no", false), ("", false),
        ] {
            assert_eq!(parse_force_flag(v), want, "value {v:?}");
        }
    }
}

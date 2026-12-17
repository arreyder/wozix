//! Shared sibling-worktree pin resolution (A2-1419).
//!
//! Several ROCK slices compile or pin sources from a *later* branch
//! than their base (e.g. slice 74 pins `a2-1390`), so their tree
//! loader first searches candidate worktree paths and verifies the
//! pinned file's SHA-256. Sibling worktrees are deleted once their
//! branch folds, which silently breaks those loaders in every later
//! base. The fallback here materializes the pinned files from the
//! git object store (the commit remains reachable from the shared
//! object database) under a temp dir, with the same SHA-256
//! verification before use.

use std::path::{Path, PathBuf};
use std::process::Command;

/// Read one blob from `rev:path` via `git cat-file`.
pub fn git_blob(repo: &Path, rev: &str, rel: &str) -> Option<Vec<u8>> {
    let out = Command::new("git")
        .args(["-C", &repo.to_string_lossy(), "cat-file", "-p", &format!("{rev}:{rel}")])
        .output()
        .ok()?;
    if out.status.success() {
        Some(out.stdout)
    } else {
        None
    }
}

/// Materialize `files` at `rev` into a temp dir, verifying
/// `verify_rel` against `verify_sha` before writing anything.
pub fn materialize_from_git(
    rev: &str,
    files: &[&str],
    verify_rel: &str,
    verify_sha: &str,
) -> Result<PathBuf, String> {
    let root = crate::driver::root();
    let mut repos: Vec<PathBuf> = vec![root.clone()];
    if let Some(apple) = root.parent().and_then(|p| p.parent()) {
        let main = apple.join("apple2-lab");
        if main.is_dir() {
            repos.push(main);
        }
    }
    for repo in &repos {
        let Some(first) = git_blob(repo, rev, verify_rel) else {
            continue;
        };
        if crate::sha256::sha256_hex(&first) != verify_sha {
            continue;
        }
        let dir = std::env::temp_dir().join(format!("a2-pinned-{}", &rev[..8.min(rev.len())]));
        let mut contents: Vec<(&str, Vec<u8>)> = vec![(verify_rel, first)];
        let mut ok = true;
        for rel in files {
            if *rel == verify_rel {
                continue;
            }
            match git_blob(repo, rev, rel) {
                Some(b) => contents.push((rel, b)),
                None => {
                    ok = false;
                    break;
                }
            }
        }
        if !ok {
            continue;
        }
        for (rel, bytes) in &contents {
            let dest = dir.join(rel);
            if let Some(parent) = dest.parent() {
                let _ = std::fs::create_dir_all(parent);
            }
            // Skip files already materialized with the right bytes, and
            // publish the rest via tmp+rename so concurrent readers in
            // the same process never observe a torn file (A2-1420).
            let existing = std::fs::read(&dest).unwrap_or_default();
            if existing == *bytes {
                continue;
            }
            let tmp = dest.with_extension(format!("tmp{}", std::process::id()));
            if std::fs::write(&tmp, bytes).is_err() || std::fs::rename(&tmp, &dest).is_err() {
                ok = false;
                break;
            }
        }
        if ok {
            return Ok(dir);
        }
    }
    Err(format!(
        "no git object {rev} reachable from {} verified against {verify_sha}",
        repos.iter().map(|p| p.display().to_string()).collect::<Vec<_>>().join(", ")
    ))
}

/// Resolve a pinned tree: first candidate whose `verify_rel` matches
/// `verify_sha` wins; otherwise materialize from the git object.
pub fn resolve_pinned_tree(
    candidates: Vec<PathBuf>,
    rev: &str,
    files: &[&str],
    verify_rel: &str,
    verify_sha: &str,
) -> Result<PathBuf, String> {
    let mut tried: Vec<String> = Vec::new();
    for cand in &candidates {
        let bytes = std::fs::read(cand.join(verify_rel)).unwrap_or_default();
        if crate::sha256::sha256_hex(&bytes) == verify_sha {
            return Ok(cand.clone());
        }
        tried.push(cand.display().to_string());
    }
    match materialize_from_git(rev, files, verify_rel, verify_sha) {
        Ok(dir) => Ok(dir),
        Err(e) => Err(format!(
            "no pinned tree (tried {}{}); {e}",
            tried.join(", "),
            if tried.is_empty() { "no candidates" } else { "" }
        )),
    }
}

//! A2-1419/A2-1425: the shared git-object fallback materializes pinned
//! trees from the object store when sibling worktree candidates are
//! absent or wrong, with exact SHA-256 verification of every file and
//! atomic temp+rename publication (no parallel test race).

use a2_ephyra_adapter::pin_tree::{materialize_from_git, resolve_pinned_tree, PinFile};
use std::path::PathBuf;

fn file_sha(dir: &std::path::Path, rel: &str) -> String {
    let bytes = std::fs::read(dir.join(rel)).expect("materialized file reads");
    a2_ephyra_adapter::sha256::sha256_hex(&bytes)
}

#[test]
fn git_object_fallback_materializes_caf_tree() {
    let rev = "edcca58b6ab52bddd972c4b6a651b5861822474b";
    let files = [
        PinFile { rel: "sdk/maux/common/cogs_async.c", sha: a2_ephyra_adapter::cogs_async_fetch::CAF_ASYNC_SHA },
        PinFile { rel: "sdk/maux/include/cogs.h", sha: a2_ephyra_adapter::cogs_async_fetch::CAF_COGS_H_SHA },
        PinFile { rel: "apps/maux/cogsfetch_core.h", sha: a2_ephyra_adapter::cogs_async_fetch::CAF_CORE_SHA },
        PinFile { rel: "apps/maux/cogsfetch.c", sha: a2_ephyra_adapter::cogs_async_fetch::CAF_FETCH_SHA },
    ];
    let dir = materialize_from_git(rev, &files).expect("materialize caf tree from git");
    for f in &files {
        assert_eq!(file_sha(&dir, f.rel), f.sha, "{}", f.rel);
    }
}

#[test]
fn resolve_with_absent_candidates_falls_back_to_git() {
    let files = [
        PinFile { rel: "sdk/maux/common/net.c", sha: a2_ephyra_adapter::pty_a2xterm_poll::PT_NET_C_SHA },
        PinFile { rel: "sdk/maux/include/net.h", sha: a2_ephyra_adapter::pty_a2xterm_poll::PT_NET_H_SHA },
    ];
    let dir = resolve_pinned_tree(
        &[PathBuf::from("/nonexistent/a2-1399-absent")],
        "4d6c3552b18e3b4e5fc6bc1848f0cab656362e2b",
        &files,
    )
    .expect("resolve falls back to git object");
    for f in &files {
        assert_eq!(file_sha(&dir, f.rel), f.sha, "{}", f.rel);
    }
}

#[test]
fn wrong_sha_is_rejected() {
    let files = [PinFile {
        rel: "sdk/maux/common/cogs_async.c",
        sha: "0000000000000000000000000000000000000000000000000000000000000000",
    }];
    let err = materialize_from_git("edcca58b6ab52bddd972c4b6a651b5861822474b", &files);
    assert!(err.is_err(), "wrong verify sha must fail: {err:?}");
}

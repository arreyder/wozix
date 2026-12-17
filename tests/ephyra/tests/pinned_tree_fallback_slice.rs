//! A2-1419: the shared git-object fallback materializes pinned trees
//! from the object store when sibling worktree candidates are absent
//! or wrong, with exact SHA-256 verification before use.

use a2_ephyra_adapter::pinned_tree::{materialize_from_git, resolve_pinned_tree};
use std::path::PathBuf;

fn file_sha(dir: &std::path::Path, rel: &str) -> String {
    let bytes = std::fs::read(dir.join(rel)).expect("materialized file reads");
    a2_ephyra_adapter::sha256::sha256_hex(&bytes)
}

#[test]
fn git_object_fallback_materializes_caf_tree() {
    let rev = "edcca58b6ab52bddd972c4b6a651b5861822474b";
    let files = [
        "sdk/maux/common/cogs_async.c",
        "sdk/maux/include/cogs.h",
        "apps/maux/cogsfetch_core.h",
        "apps/maux/cogsfetch.c",
    ];
    let dir = materialize_from_git(
        rev,
        &files,
        files[0],
        a2_ephyra_adapter::cogs_async_fetch::CAF_ASYNC_SHA,
    )
    .expect("materialize caf tree from git");
    assert_eq!(
        file_sha(&dir, files[0]),
        a2_ephyra_adapter::cogs_async_fetch::CAF_ASYNC_SHA
    );
    assert_eq!(
        file_sha(&dir, files[1]),
        a2_ephyra_adapter::cogs_async_fetch::CAF_COGS_H_SHA
    );
    assert_eq!(
        file_sha(&dir, files[2]),
        a2_ephyra_adapter::cogs_async_fetch::CAF_CORE_SHA
    );
    assert_eq!(
        file_sha(&dir, files[3]),
        a2_ephyra_adapter::cogs_async_fetch::CAF_FETCH_SHA
    );
}

#[test]
fn resolve_with_absent_candidates_falls_back_to_git() {
    let dir = resolve_pinned_tree(
        vec![PathBuf::from("/nonexistent/a2-1399-absent")],
        "4d6c3552b18e3b4e5fc6bc1848f0cab656362e2b",
        &["sdk/maux/common/net.c", "sdk/maux/include/net.h"],
        "sdk/maux/common/net.c",
        a2_ephyra_adapter::pty_a2xterm_poll::PT_NET_C_SHA,
    )
    .expect("resolve falls back to git object");
    assert_eq!(
        file_sha(&dir, "sdk/maux/common/net.c"),
        a2_ephyra_adapter::pty_a2xterm_poll::PT_NET_C_SHA
    );
    assert_eq!(
        file_sha(&dir, "sdk/maux/include/net.h"),
        a2_ephyra_adapter::pty_a2xterm_poll::PT_NET_H_SHA
    );
}

#[test]
fn wrong_sha_is_rejected() {
    let err = materialize_from_git(
        "edcca58b6ab52bddd972c4b6a651b5861822474b",
        &["sdk/maux/common/cogs_async.c"],
        "sdk/maux/common/cogs_async.c",
        "0000000000000000000000000000000000000000000000000000000000000000",
    );
    assert!(err.is_err(), "wrong verify sha must fail: {err:?}");
}

//! ROCK Slice 130 `userland_polish_contract` (A2-1628): pin A2-1616
//! (`6d4d1cc9`, carried cleanly by the A2-1625 fold head `2f211491`).
//! Deterministic, HOST/model-only coverage of the userland polish:
//!
//! * `free`'s direct-boot MainRAM label (`kernel flat + VFS/drivers +
//!   video/io`, the stale ProDOS-MLI wording gone, printed via the
//!   `free_core.h` macro);
//! * `watch`'s shell-metacharacter detection (`| & ; < > $ ` \ " ' ( )
//!   { } * ? [ ] ~` and line ends; `#`/`!` stay literal) with the
//!   `-x`-overridable wrap through `/bin/msh -c` and `wt_join`'s
//!   bounded single-space join;
//! * the `utmp` lifecycle: console `tty1..4` records (session key
//!   `getsid() ?: getpid()`), the SSC getty (`ttya0`) and inetd's
//!   telnet `ptysN` records, the compact `ut_append`/`ut_drop` pair and
//!   the read-all rewrite that compacts zeroed records;
//! * `LOGIN_REQUIRED=NO|YES` gating across console (mshwrap `execve`
//!   `/bin/login`), getty (`-r -l ttya0`) and inetd (shell programs
//!   only), and the pure `rc_login.h` byte scanner (7-bit normalize,
//!   case-insensitive key, default 0).
//!
//! Every mutation is an anchored edit of the pinned tree; each must be
//! killed by a model-line mismatch (`sig=urp:line*`), never by a struct
//! pin or a build error.

use crate::case::{URPInput, URPCase};
use serde::{Deserialize, Serialize};
use std::path::{Path, PathBuf};
use std::sync::OnceLock;
#[cfg(test)]
use std::collections::BTreeSet;

pub const URP_REV: &str = "2f2114910d9796f007653e72257f4fa2063a052e";
pub const URP_FREE_CORE_SHA: &str = "97d68806a6bf4e050dc8221f6af5d1b4d0f1647a3aeb6487cda4646ec5a10f18";
pub const URP_FREE_SHA: &str = "f460de7f1462c806e0422e3da9223c3762958147750c8aebf9bde3c791e98e93";
pub const URP_WATCH_CORE_SHA: &str = "381c52b2ee6e63a694d61b69a31900c28ece064240dc84f3d04247d22fe4594a";
pub const URP_WATCH_SHA: &str = "a909330b9b1ff7bc09e7a896d7c8541f92d6e63ef17806e949daf4daeb8ea0a9";
pub const URP_UTMP_SHA: &str = "b978778188c3aa6cb0546f0973d27e96cf7a9f743238f692a6dbb9edc9d07036";
pub const URP_TTYNAME_SHA: &str = "3ff6967ffc11d97518e2eca3e31ba99b51d1b45d80acbe921c38ff188ae5d1b5";
pub const URP_RC_LOGIN_SHA: &str = "5f6658003a209e8d892c968f4062b4e063812c85aef8011286b42bc9470d5dad";
pub const URP_RC_CONF_SHA: &str = "cb5f0065296b0993abc5fa3681d2ab81007238eeb0fbc48209f9f11996869f7f";
pub const URP_MSHWRAP_SHA: &str = "724d20d9862a1edd958b2d2beb8736a25c3306bd0eceb7e914c97839d87786c3";
pub const URP_GETTY_SHA: &str = "582ca6b6e44d7359e51393af6dc961df3ff7a0f916015b367eead3d614c6e274";
pub const URP_INETD_SHA: &str = "0d13e917f41aa8b6c8faed5f015671d39e2e761877cc971058c92e59a3a05407";

const REL_FREE_CORE: &str = "apps/maux/free_core.h";
const REL_FREE: &str = "apps/maux/free.c";
const REL_WATCH_CORE: &str = "apps/maux/watch_core.h";
const REL_WATCH: &str = "apps/maux/watch.c";
const REL_UTMP: &str = "apps/maux/utmp.h";
const REL_TTYNAME: &str = "apps/maux/ttyname.h";
const REL_RC_LOGIN: &str = "apps/maux/rc_login.h";
const REL_RC_CONF: &str = "apps/maux/rc_conf.h";
const REL_MSHWRAP: &str = "apps/maux/mshwrap.c";
const REL_GETTY: &str = "apps/maux/getty.c";
const REL_INETD: &str = "apps/maux/inetd.c";

fn urp_files() -> Vec<crate::pin_tree::PinFile<'static>> {
    use crate::pin_tree::PinFile;
    vec![
        PinFile { rel: REL_FREE_CORE, sha: URP_FREE_CORE_SHA },
        PinFile { rel: REL_FREE, sha: URP_FREE_SHA },
        PinFile { rel: REL_WATCH_CORE, sha: URP_WATCH_CORE_SHA },
        PinFile { rel: REL_WATCH, sha: URP_WATCH_SHA },
        PinFile { rel: REL_UTMP, sha: URP_UTMP_SHA },
        PinFile { rel: REL_TTYNAME, sha: URP_TTYNAME_SHA },
        PinFile { rel: REL_RC_LOGIN, sha: URP_RC_LOGIN_SHA },
        PinFile { rel: REL_RC_CONF, sha: URP_RC_CONF_SHA },
        PinFile { rel: REL_MSHWRAP, sha: URP_MSHWRAP_SHA },
        PinFile { rel: REL_GETTY, sha: URP_GETTY_SHA },
        PinFile { rel: REL_INETD, sha: URP_INETD_SHA },
    ]
}
fn urp_candidates() -> Vec<PathBuf> {
    let mut cands = Vec::new();
    if let Ok(p) = std::env::var("A2_URP_TREE") { cands.push(PathBuf::from(p)); }
    let root = crate::driver::root();
    if let Some(parent) = root.parent() { cands.push(parent.join("a2-1625")); }
    cands.push(root);
    cands
}
/// Resolve the pinned A2-1616/fold tree (env override, sibling
/// `a2-1625`, this worktree, else strict git-object materialization at
/// `URP_REV`).
pub fn urp_tree() -> Result<PathBuf, String> {
    crate::pin_tree::resolve_pinned_tree(&urp_candidates(), URP_REV, &urp_files())
}

/// The intended shell metacharacters (`watch_core.h`'s parsing set, the
/// C literal decoded): `| & ; < > $ \` \ " ' ( ) { } * ? [ ] ~`.
const META_SET: &str = "|&;<>$`\\\"'(){}*?[]~";
/// The raw `watch_core.h` meta line, for the exact-line probe.
const META_LINE: &str = "static const char meta[] = \"|&;<>$`\\\\\\\"'(){}*?[]~\";";
/// The stale pre-A2-1616 MainRAM wording (must not come back).
const STALE_LABEL: &str = "MainRAM:  64 KiB fixed (kernel flat + ProDOS MLI";
const FRESH_LABEL: &str = "MainRAM:  64 KiB fixed (kernel flat + VFS/drivers + video/io)";

fn one(src: &str, old: &str, new: &str) -> Result<String, String> {
    if src.matches(old).count() != 1 {
        return Err(format!("anchor {:?} not unique ({})", old, src.matches(old).count()));
    }
    Ok(src.replacen(old, new, 1))
}
fn all(src: &str, old: &str, new: &str) -> Result<String, String> {
    if !src.contains(old) {
        return Err(format!("anchor {:?} missing", old));
    }
    Ok(src.replace(old, new))
}

fn mutated(mode: UrpMut, rel: &str, src: &str) -> Result<String, String> {
    match (mode, rel) {
        (UrpMut::Clean, _) => Ok(src.to_string()),
        (UrpMut::FreeLabelReverted, REL_FREE_CORE) => one(src,
            FRESH_LABEL, "MainRAM:  64 KiB fixed (kernel flat + ProDOS MLI + video/io)"),
        (UrpMut::FreeMacroDropped, REL_FREE) => one(src,
            "fputs(FREE_MAINRAM_LINE, stdout);", "fputs(\"\", stdout);"),
        (UrpMut::FreeIncludeDropped, REL_FREE) => one(src,
            "#include \"free_core.h\"", "#include \"free_stale.h\""),
        (UrpMut::FreeInlineLiteral, REL_FREE) => one(src,
            "fputs(FREE_MAINRAM_LINE, stdout);", "fputs(\"MainRAM:  stale\\n\", stdout);"),
        (UrpMut::MetaPipeDropped, REL_WATCH_CORE) => one(src,
            META_LINE,
            "static const char meta[] = \"&;<>$`\\\\\\\"'(){}*?[]~\";"),
        (UrpMut::MetaLineendDropped, REL_WATCH_CORE) => one(src,
            "if (c == '\\n' || c == '\\r')", "if (0)"),
        (UrpMut::MetaStrchrDropped, REL_WATCH_CORE) => one(src,
            "if (strchr(meta, (int)c))", "if (0)"),
        (UrpMut::ArgvScanDropped, REL_WATCH_CORE) => one(src,
            "if (av[i] && wt_needs_shell(av[i]))", "if (0)"),
        (UrpMut::WatchShellDropped, REL_WATCH) => one(src,
            "shell = !xflag && wt_needs_shell_argv(&argv[i], argc - i);",
            "shell = 0;"),
        (UrpMut::WatchXDropped, REL_WATCH) => one(src,
            "} else if (!strcmp(argv[i], \"-x\")) {", "} else if (!strcmp(argv[i], \"-y\")) {"),
        (UrpMut::JoinSepDropped, REL_WATCH_CORE) => one(src,
            "out[used++] = ' ';", "out[used++] = '-';"),
        (UrpMut::JoinCapDropped, REL_WATCH_CORE) => all(src,
            "if (used + 1 >= cap)", "if (0)"),
        (UrpMut::JoinNulDropped, REL_WATCH_CORE) => one(src,
            "out[used] = 0;", "out[used] = 'X';"),
        (UrpMut::TtyRangeDropped, REL_TTYNAME) => one(src,
            "if (s >= 0x80 && s < 0x84) {", "if (s >= 0x80 && s < 0x82) {"),
        (UrpMut::TtyDigitDropped, REL_TTYNAME) => one(src,
            "buf[3] = (char)('1' + (s - 0x80));", "buf[3] = (char)('1' + 0);"),
        (UrpMut::TtyEnvDropped, REL_TTYNAME) => one(src,
            "if (t && t[0] == 't' && t[1] == 't' && t[2] == 'y' &&",
            "if (t && t[0] == 'x' && t[1] == 't' && t[2] == 'y' &&"),
        (UrpMut::MwLineDropped, REL_MSHWRAP) => one(src,
            "tty_of_fd(0, mw_utmp_line);", "tty_of_fd(1, mw_utmp_line);"),
        (UrpMut::MwKeyDropped, REL_MSHWRAP) => one(src,
            "e.getty = (unsigned char)(getsid(getpid()) ? getsid(getpid()) : getpid());",
            "e.getty = (unsigned char)getpid();"),
        (UrpMut::MwAddDropped, REL_MSHWRAP) => one(src,
            "mw_utmp_path = ut_write(&e);", "mw_utmp_path = 0;"),
        (UrpMut::MwDelDropped, REL_MSHWRAP) => one(src,
            "ut_update(mw_utmp_path, mw_utmp_line, 0);", "ut_update(mw_utmp_path, \"\", 0);"),
        (UrpMut::GettyNameDropped, REL_GETTY) => one(src,
            "#define TTY_NAME \"ttya0\"", "#define TTY_NAME \"ttyb0\""),
        (UrpMut::GettyWriteDropped, REL_GETTY) => all(src,
            "path = ut_write(&e);", "path = 0;"),
        (UrpMut::GettyDelDropped, REL_GETTY) => all(src,
            "ut_update(path, TTY_NAME, 0);", "ut_update(path, \"\", 0);"),
        (UrpMut::UtUpdateDropped, REL_UTMP) => one(src,
            "if (!strncmp(all[i].line, line, UT_LINE))", "if (0)"),
        (UrpMut::UtPtyDigitDropped, REL_UTMP) => one(src,
            "buf[4] = (char)('0' + idx);", "buf[4] = '0';"),
        (UrpMut::UtPtyBoundDropped, REL_UTMP) => one(src,
            "if (idx >= 0 && idx <= 9) {", "if (idx >= 0 && idx <= 0) {"),
        (UrpMut::UtAppendModeDropped, REL_UTMP) => one(src,
            "fd = open(utmp_paths[i], O_WRONLY | O_CREAT | O_APPEND, 0644);",
            "fd = open(utmp_paths[i], O_WRONLY | O_CREAT | O_TRUNC, 0644);"),
        (UrpMut::UtDropZeroDropped, REL_UTMP) => one(src,
            "if (lseek(fd, -(int)UT_SIZE, SEEK_CUR) < 0 ||\n            write(fd, zero, UT_SIZE) != UT_SIZE)",
            "if (lseek(fd, -(int)UT_SIZE, SEEK_CUR) < 0 ||\n            write(fd, r, UT_SIZE) != UT_SIZE)"),
        (UrpMut::InetdPtyArgDropped, REL_INETD) => one(src,
            "ut_pty_line(utmp_line, pty_idx);", "ut_pty_line(utmp_line, 0);"),
        (UrpMut::InetdAddDropped, REL_INETD) => one(src,
            "utmp_path = ut_append(&e);", "utmp_path = 0;"),
        (UrpMut::InetdDropDropped, REL_INETD) => one(src,
            "ut_drop(utmp_path, utmp_line);", "ut_drop(utmp_path, \"zz\");"),
        (UrpMut::MwGateDropped, REL_MSHWRAP) => one(src,
            "if (rl_login_required())", "if (0 && rl_login_required())"),
        (UrpMut::MwExecDropped, REL_MSHWRAP) => one(src,
            "execve(\"/bin/login\", av, environ ? environ : empty_env);",
            "execve(\"/bin/sh\", av, environ ? environ : empty_env);"),
        (UrpMut::GettyGateDropped, REL_GETTY) => one(src,
            "if (use_login || rl_login_required()) {", "if (use_login) {"),
        (UrpMut::GettyArgvDropped, REL_GETTY) => one(src,
            "argv[0] = login;\n        argv[1] = rflag;\n        argv[2] = lflag;",
            "argv[0] = login;\n        argv[1] = rflag;\n        argv[2] = rflag;"),
        (UrpMut::InetdBaseDropped, REL_INETD) => one(src,
            "if (strcmp(base, \"msh\") != 0 && strcmp(base, \"msh.real\") != 0)",
            "if (0)"),
        (UrpMut::InetdGateDropped, REL_INETD) => one(src,
            "return rl_login_required();", "return 0;"),
        (UrpMut::InetdProgDropped, REL_INETD) => one(src,
            "prog = \"/bin/login\";", "prog = svc->prog;"),
        (UrpMut::InetdArgvDropped, REL_INETD) => one(src,
            "        argv[na++] = (char *)\"-r\";\n                argv[na++] = (char *)\"-l\";\n                argv[na++] = utmp_line;",
            "        argv[na++] = (char *)\"-R\";\n                argv[na++] = (char *)\"-l\";\n                argv[na++] = utmp_line;"),
        (UrpMut::RcDefaultFlipped, REL_RC_LOGIN) => one(src,
            "if (fd < 0)\n        return 0;", "if (fd < 0)\n        return 1;"),
        (UrpMut::RcNormDropped, REL_RC_LOGIN) => one(src, "c &= 0x7F;", "c &= 0xFF;"),
        (UrpMut::RcKeyDropped, REL_RC_LOGIN) => one(src,
            "#define RL_KEY_LEN 14u", "#define RL_KEY_LEN 13u"),
        (UrpMut::RcResultFlipped, REL_RC_LOGIN) => one(src,
            "return s.found && s.yes ? 1 : 0;", "return s.found ? 1 : 0;"),
        (UrpMut::RcConfFieldDropped, REL_RC_CONF) => one(src,
            "int  login_required;", "int  login_optional;"),
        _ => Ok(src.to_string()),
    }
}

// ---- build ---------------------------------------------------------------
struct UrpBuild {
    // free (kind 0)
    g_free_label: bool,
    g_free_stale: bool,
    g_free_macro: bool,
    g_free_include: bool,
    g_free_noinline: bool,
    // watch (kind 1)
    g_meta_set: bool,
    g_meta_lineend: bool,
    g_meta_strchr: bool,
    g_argv_scan: bool,
    g_watch_shell: bool,
    g_watch_x: bool,
    g_join_sep: bool,
    g_join_cap: bool,
    g_join_nul: bool,
    // utmp (kind 2)
    g_tty_cons: bool,
    g_tty_digit: bool,
    g_tty_env: bool,
    g_mw_line: bool,
    g_mw_key: bool,
    g_mw_add: bool,
    g_mw_del: bool,
    g_getty_name: bool,
    g_getty_write: bool,
    g_getty_del: bool,
    g_ut_pty: bool,
    g_ut_append: bool,
    g_ut_drop: bool,
    g_ut_update: bool,
    g_inetd_pty: bool,
    g_inetd_add: bool,
    g_inetd_drop: bool,
    // gating (kind 3)
    g_mw_gate: bool,
    g_mw_exec: bool,
    g_getty_gate: bool,
    g_getty_argv: bool,
    g_inetd_base: bool,
    g_inetd_gate: bool,
    g_inetd_prog: bool,
    g_inetd_argv: bool,
    g_rc_default: bool,
    g_rc_norm: bool,
    g_rc_key: bool,
    g_rc_result: bool,
    g_rc_conf: bool,
}

fn build(mode: UrpMut) -> Result<UrpBuild, String> {
    let tree = urp_tree()?;
    build_at(&tree, mode)
}

fn build_at(tree: &Path, mode: UrpMut) -> Result<UrpBuild, String> {
    let rd = |rel: &str| std::fs::read_to_string(tree.join(rel)).map_err(|e| format!("read {rel}: {e}"));
    let free_core = mutated(mode, REL_FREE_CORE, &rd(REL_FREE_CORE)?)?;
    let free_c = mutated(mode, REL_FREE, &rd(REL_FREE)?)?;
    let watch_core = mutated(mode, REL_WATCH_CORE, &rd(REL_WATCH_CORE)?)?;
    let watch_c = mutated(mode, REL_WATCH, &rd(REL_WATCH)?)?;
    let utmp = mutated(mode, REL_UTMP, &rd(REL_UTMP)?)?;
    let ttyname = mutated(mode, REL_TTYNAME, &rd(REL_TTYNAME)?)?;
    let rc_login = mutated(mode, REL_RC_LOGIN, &rd(REL_RC_LOGIN)?)?;
    let rc_conf = mutated(mode, REL_RC_CONF, &rd(REL_RC_CONF)?)?;
    let mshwrap = mutated(mode, REL_MSHWRAP, &rd(REL_MSHWRAP)?)?;
    let getty = mutated(mode, REL_GETTY, &rd(REL_GETTY)?)?;
    let inetd = mutated(mode, REL_INETD, &rd(REL_INETD)?)?;
    Ok(UrpBuild {
        g_free_label: free_core.contains(FRESH_LABEL) && free_core.contains("#define FREE_MAINRAM_LINE"),
        g_free_stale: !free_core.contains(STALE_LABEL) && free_c.contains("FREE_MAINRAM_LINE"),
        g_free_macro: free_c.contains("fputs(FREE_MAINRAM_LINE, stdout);"),
        g_free_include: free_c.contains("#include \"free_core.h\""),
        g_free_noinline: !free_c.contains("MainRAM:"),
        g_meta_set: watch_core.lines().any(|l| l.trim() == META_LINE),
        g_meta_lineend: watch_core.contains("if (c == '\\n' || c == '\\r')"),
        g_meta_strchr: watch_core.contains("if (strchr(meta, (int)c))"),
        g_argv_scan: watch_core.contains("if (av[i] && wt_needs_shell(av[i]))"),
        g_watch_shell: watch_c.contains("shell = !xflag && wt_needs_shell_argv(&argv[i], argc - i);"),
        g_watch_x: watch_c.contains("} else if (!strcmp(argv[i], \"-x\")) {"),
        g_join_sep: watch_core.contains("out[used++] = ' ';"),
        g_join_cap: watch_core.matches("if (used + 1 >= cap)").count() == 2,
        g_join_nul: watch_core.contains("out[used] = 0;"),
        g_tty_cons: ttyname.contains("if (s >= 0x80 && s < 0x84) {"),
        g_tty_digit: ttyname.contains("buf[3] = (char)('1' + (s - 0x80));"),
        g_tty_env: ttyname.contains("const char *t = getenv(\"MAUX_TTY\");")
            && ttyname.contains("if (t && t[0] == 't' && t[1] == 't' && t[2] == 'y' &&"),
        g_mw_line: mshwrap.contains("tty_of_fd(0, mw_utmp_line);"),
        g_mw_key: mshwrap.contains("e.getty = (unsigned char)(getsid(getpid()) ? getsid(getpid()) : getpid());"),
        g_mw_add: mshwrap.contains("mw_utmp_path = ut_write(&e);"),
        g_mw_del: mshwrap.contains("ut_update(mw_utmp_path, mw_utmp_line, 0);"),
        g_getty_name: getty.contains("#define TTY_NAME \"ttya0\""),
        g_getty_write: getty.contains("path = ut_write(&e);"),
        g_getty_del: getty.contains("ut_update(path, TTY_NAME, 0);"),
        g_ut_pty: utmp.contains("buf[4] = (char)('0' + idx);") && utmp.contains("if (idx >= 0 && idx <= 9) {"),
        g_ut_append: utmp.contains("fd = open(utmp_paths[i], O_WRONLY | O_CREAT | O_APPEND, 0644);")
            && utmp.contains("if (write(fd, r, UT_SIZE) == UT_SIZE) {"),
        g_ut_drop: utmp.contains("if (strncmp((const char *)(r + 4), line, UT_LINE))")
            && utmp.contains("if (lseek(fd, -(int)UT_SIZE, SEEK_CUR) < 0 ||")
            && utmp.contains("write(fd, zero, UT_SIZE) != UT_SIZE"),
        g_ut_update: utmp.contains("if (!strncmp(all[i].line, line, UT_LINE))"),
        g_inetd_pty: inetd.contains("ut_pty_line(utmp_line, pty_idx);"),
        g_inetd_add: inetd.contains("utmp_path = ut_append(&e);"),
        g_inetd_drop: inetd.contains("ut_drop(utmp_path, utmp_line);"),
        g_mw_gate: mshwrap.contains("if (rl_login_required())"),
        g_mw_exec: mshwrap.contains("execve(\"/bin/login\", av, environ ? environ : empty_env);"),
        g_getty_gate: getty.contains("if (use_login || rl_login_required()) {"),
        g_getty_argv: getty.contains("argv[0] = login;\n        argv[1] = rflag;\n        argv[2] = lflag;"),
        g_inetd_base: inetd.contains("if (strcmp(base, \"msh\") != 0 && strcmp(base, \"msh.real\") != 0)"),
        g_inetd_gate: inetd.contains("return rl_login_required();"),
        g_inetd_prog: inetd.contains("prog = \"/bin/login\";"),
        g_inetd_argv: inetd.contains("        argv[na++] = (char *)\"-r\";\n                argv[na++] = (char *)\"-l\";\n                argv[na++] = utmp_line;"),
        g_rc_default: rc_login.contains("if (fd < 0)\n        return 0;"),
        g_rc_norm: rc_login.contains("c &= 0x7F;"),
        g_rc_key: rc_login.contains("#define RL_KEY \"LOGIN_REQUIRED\"") && rc_login.contains("#define RL_KEY_LEN 14u"),
        g_rc_result: rc_login.contains("return s.found && s.yes ? 1 : 0;"),
        g_rc_conf: rc_conf.contains("int  login_required;"),
    })
}

fn urp_flags(b: &UrpBuild) -> Vec<(&'static str, bool)> {
    vec![
        ("free_label", b.g_free_label), ("free_stale", b.g_free_stale),
        ("free_macro", b.g_free_macro), ("free_include", b.g_free_include),
        ("free_noinline", b.g_free_noinline),
        ("meta_set", b.g_meta_set), ("meta_lineend", b.g_meta_lineend),
        ("meta_strchr", b.g_meta_strchr), ("argv_scan", b.g_argv_scan),
        ("watch_shell", b.g_watch_shell), ("watch_x", b.g_watch_x),
        ("join_sep", b.g_join_sep), ("join_cap", b.g_join_cap), ("join_nul", b.g_join_nul),
        ("tty_cons", b.g_tty_cons), ("tty_digit", b.g_tty_digit), ("tty_env", b.g_tty_env),
        ("mw_line", b.g_mw_line), ("mw_key", b.g_mw_key), ("mw_add", b.g_mw_add),
        ("mw_del", b.g_mw_del), ("getty_name", b.g_getty_name),
        ("getty_write", b.g_getty_write), ("getty_del", b.g_getty_del),
        ("ut_pty", b.g_ut_pty), ("ut_append", b.g_ut_append), ("ut_drop", b.g_ut_drop),
        ("ut_update", b.g_ut_update), ("inetd_pty", b.g_inetd_pty), ("inetd_add", b.g_inetd_add),
        ("inetd_drop", b.g_inetd_drop),
        ("mw_gate", b.g_mw_gate), ("mw_exec", b.g_mw_exec), ("getty_gate", b.g_getty_gate),
        ("getty_argv", b.g_getty_argv), ("inetd_base", b.g_inetd_base),
        ("inetd_gate", b.g_inetd_gate), ("inetd_prog", b.g_inetd_prog),
        ("inetd_argv", b.g_inetd_argv), ("rc_default", b.g_rc_default),
        ("rc_norm", b.g_rc_norm), ("rc_key", b.g_rc_key), ("rc_result", b.g_rc_result),
        ("rc_conf", b.g_rc_conf),
    ]
}
fn pins_ok() -> bool {
    static P: OnceLock<bool> = OnceLock::new();
    *P.get_or_init(|| match urp_tree() {
        Ok(t) => urp_pins(&t).iter().all(|(_, ok)| *ok),
        Err(_) => false,
    })
}
pub fn urp_pins(tree: &Path) -> Vec<(&'static str, bool)> {
    let rd = |rel: &str| std::fs::read(tree.join(rel)).unwrap_or_default();
    let mut v = vec![
        ("free_core.h sha", crate::sha256::sha256_hex(&rd(REL_FREE_CORE)) == URP_FREE_CORE_SHA),
        ("free.c sha", crate::sha256::sha256_hex(&rd(REL_FREE)) == URP_FREE_SHA),
        ("watch_core.h sha", crate::sha256::sha256_hex(&rd(REL_WATCH_CORE)) == URP_WATCH_CORE_SHA),
        ("watch.c sha", crate::sha256::sha256_hex(&rd(REL_WATCH)) == URP_WATCH_SHA),
        ("utmp.h sha", crate::sha256::sha256_hex(&rd(REL_UTMP)) == URP_UTMP_SHA),
        ("ttyname.h sha", crate::sha256::sha256_hex(&rd(REL_TTYNAME)) == URP_TTYNAME_SHA),
        ("rc_login.h sha", crate::sha256::sha256_hex(&rd(REL_RC_LOGIN)) == URP_RC_LOGIN_SHA),
        ("rc_conf.h sha", crate::sha256::sha256_hex(&rd(REL_RC_CONF)) == URP_RC_CONF_SHA),
        ("mshwrap.c sha", crate::sha256::sha256_hex(&rd(REL_MSHWRAP)) == URP_MSHWRAP_SHA),
        ("getty.c sha", crate::sha256::sha256_hex(&rd(REL_GETTY)) == URP_GETTY_SHA),
        ("inetd.c sha", crate::sha256::sha256_hex(&rd(REL_INETD)) == URP_INETD_SHA),
    ];
    match build_at(tree, UrpMut::Clean) {
        Ok(b) => v.extend(urp_flags(&b)),
        Err(e) => v.push(("build", e.is_empty())),
    }
    v
}

// ---- model ---------------------------------------------------------------
fn meta_pred(b: &UrpBuild, c: char) -> bool {
    if !b.g_meta_strchr { return false; }
    if b.g_meta_set && META_SET.contains(c) { return true; }
    if b.g_meta_lineend && (c == '\n' || c == '\r') { return true; }
    false
}

fn model_line(b: &UrpBuild, inp: &URPInput) -> String {
    match inp.kind {
        0 => {
            let ok = match inp.p0 {
                0 => b.g_free_label,
                1 => b.g_free_stale,
                2 => b.g_free_macro && b.g_free_include,
                3 => b.g_free_noinline,
                4 => b.g_free_label && b.g_free_stale && b.g_free_macro && b.g_free_include,
                _ => b.g_free_label && b.g_free_stale && b.g_free_macro && b.g_free_include && b.g_free_noinline,
            };
            format!("0 {}", ok as u8)
        }
        1 => {
            let v: u64 = match inp.p0 {
                0 => meta_pred(b, '|') as u64,
                1 => meta_pred(b, '#') as u64,
                2 => meta_pred(b, '\n') as u64,
                3 => meta_pred(b, 'a') as u64,
                4 => (b.g_argv_scan && b.g_watch_shell && b.g_watch_x && b.g_meta_strchr) as u64,
                _ => b.g_join_sep as u64 + 2 * b.g_join_nul as u64 + 4 * b.g_join_cap as u64,
            };
            format!("1 {}", v)
        }
        2 => {
            let s: String = match inp.p0 {
                0 => if b.g_tty_cons && b.g_tty_digit && b.g_tty_env && b.g_mw_line && b.g_mw_key && b.g_mw_add {
                    "2 tty2:S".into()
                } else { "2 ?".into() },
                1 => if b.g_getty_name && b.g_getty_write { "2 ttya0:G".into() } else { "2 ?".into() },
                2 => if b.g_ut_pty && b.g_ut_append && b.g_inetd_pty && b.g_inetd_add { "2 ptys3:A".into() } else { "2 ?".into() },
                3 => if b.g_ut_drop && b.g_inetd_drop { "2 drop:ptysN".into() } else { "2 drop:?".into() },
                4 => if b.g_mw_del { "2 drop:tty2".into() } else { "2 drop:?".into() },
                _ => if b.g_ut_update && b.g_getty_del { "2 drop:ttya0".into() } else { "2 drop:?".into() },
            };
            s
        }
        _ => {
            let v: u64 = match inp.p0 {
                0 => (b.g_mw_gate && b.g_mw_exec) as u64,
                1 => (b.g_getty_gate && b.g_getty_argv) as u64,
                2 => (b.g_inetd_base && b.g_inetd_gate && b.g_inetd_prog && b.g_inetd_argv) as u64,
                3 => if b.g_inetd_base { 0 } else { 1 },
                4 => if b.g_rc_default { 0 } else { 1 },
                _ => (b.g_rc_norm && b.g_rc_key && b.g_rc_result && b.g_rc_conf) as u64,
            };
            format!("3 {}", v)
        }
    }
}

fn expected_line(inp: &URPInput) -> String {
    match inp.kind {
        0 => "0 1".into(),
        1 => match inp.p0 {
            0 => "1 1".into(), 1 => "1 0".into(), 2 => "1 1".into(), 3 => "1 0".into(),
            4 => "1 1".into(), _ => "1 7".into(),
        },
        2 => match inp.p0 {
            0 => "2 tty2:S".into(), 1 => "2 ttya0:G".into(), 2 => "2 ptys3:A".into(),
            3 => "2 drop:ptysN".into(), 4 => "2 drop:tty2".into(), _ => "2 drop:ttya0".into(),
        },
        _ => match inp.p0 { 0 => "3 1".into(), 1 => "3 1".into(), 2 => "3 1".into(), 3 => "3 0".into(), 4 => "3 0".into(), _ => "3 1".into() },
    }
}

// ---- mutations -----------------------------------------------------------
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum UrpMut {
    Clean,
    FreeLabelReverted, FreeMacroDropped, FreeIncludeDropped, FreeInlineLiteral,
    MetaPipeDropped, MetaLineendDropped, MetaStrchrDropped, ArgvScanDropped, WatchShellDropped,
    WatchXDropped, JoinSepDropped, JoinCapDropped, JoinNulDropped,
    TtyRangeDropped, TtyDigitDropped, TtyEnvDropped,
    MwLineDropped, MwKeyDropped, MwAddDropped, MwDelDropped,
    GettyNameDropped, GettyWriteDropped, GettyDelDropped,
    UtUpdateDropped, UtPtyDigitDropped, UtPtyBoundDropped, UtAppendModeDropped, UtDropZeroDropped,
    InetdPtyArgDropped, InetdAddDropped, InetdDropDropped,
    MwGateDropped, MwExecDropped, GettyGateDropped, GettyArgvDropped,
    InetdBaseDropped, InetdGateDropped, InetdProgDropped, InetdArgvDropped,
    RcDefaultFlipped, RcNormDropped, RcKeyDropped, RcResultFlipped, RcConfFieldDropped,
}
pub const URP_MUTATIONS: [UrpMut; 44] = [
    UrpMut::FreeLabelReverted, UrpMut::FreeMacroDropped, UrpMut::FreeIncludeDropped,
    UrpMut::FreeInlineLiteral,
    UrpMut::MetaPipeDropped, UrpMut::MetaLineendDropped, UrpMut::MetaStrchrDropped,
    UrpMut::ArgvScanDropped, UrpMut::WatchShellDropped, UrpMut::WatchXDropped,
    UrpMut::JoinSepDropped, UrpMut::JoinCapDropped, UrpMut::JoinNulDropped,
    UrpMut::TtyRangeDropped, UrpMut::TtyDigitDropped, UrpMut::TtyEnvDropped,
    UrpMut::MwLineDropped, UrpMut::MwKeyDropped, UrpMut::MwAddDropped, UrpMut::MwDelDropped,
    UrpMut::GettyNameDropped, UrpMut::GettyWriteDropped, UrpMut::GettyDelDropped,
    UrpMut::UtUpdateDropped, UrpMut::UtPtyDigitDropped, UrpMut::UtPtyBoundDropped,
    UrpMut::UtAppendModeDropped, UrpMut::UtDropZeroDropped,
    UrpMut::InetdPtyArgDropped, UrpMut::InetdAddDropped, UrpMut::InetdDropDropped,
    UrpMut::MwGateDropped, UrpMut::MwExecDropped, UrpMut::GettyGateDropped, UrpMut::GettyArgvDropped,
    UrpMut::InetdBaseDropped, UrpMut::InetdGateDropped, UrpMut::InetdProgDropped,
    UrpMut::InetdArgvDropped,
    UrpMut::RcDefaultFlipped, UrpMut::RcNormDropped, UrpMut::RcKeyDropped, UrpMut::RcResultFlipped,
    UrpMut::RcConfFieldDropped,
];
impl UrpMut {
    pub fn tag(self) -> &'static str {
        match self {
            UrpMut::Clean => "clean",
            UrpMut::FreeLabelReverted => "FreeLabelReverted", UrpMut::FreeMacroDropped => "FreeMacroDropped",
            UrpMut::FreeIncludeDropped => "FreeIncludeDropped", UrpMut::FreeInlineLiteral => "FreeInlineLiteral",
            UrpMut::MetaPipeDropped => "MetaPipeDropped", UrpMut::MetaLineendDropped => "MetaLineendDropped",
            UrpMut::MetaStrchrDropped => "MetaStrchrDropped", UrpMut::ArgvScanDropped => "ArgvScanDropped",
            UrpMut::WatchShellDropped => "WatchShellDropped", UrpMut::WatchXDropped => "WatchXDropped",
            UrpMut::JoinSepDropped => "JoinSepDropped", UrpMut::JoinCapDropped => "JoinCapDropped",
            UrpMut::JoinNulDropped => "JoinNulDropped",
            UrpMut::TtyRangeDropped => "TtyRangeDropped", UrpMut::TtyDigitDropped => "TtyDigitDropped",
            UrpMut::TtyEnvDropped => "TtyEnvDropped",
            UrpMut::MwLineDropped => "MwLineDropped", UrpMut::MwKeyDropped => "MwKeyDropped",
            UrpMut::MwAddDropped => "MwAddDropped", UrpMut::MwDelDropped => "MwDelDropped",
            UrpMut::GettyNameDropped => "GettyNameDropped", UrpMut::GettyWriteDropped => "GettyWriteDropped",
            UrpMut::GettyDelDropped => "GettyDelDropped",
            UrpMut::UtUpdateDropped => "UtUpdateDropped", UrpMut::UtPtyDigitDropped => "UtPtyDigitDropped",
            UrpMut::UtPtyBoundDropped => "UtPtyBoundDropped", UrpMut::UtAppendModeDropped => "UtAppendModeDropped",
            UrpMut::UtDropZeroDropped => "UtDropZeroDropped",
            UrpMut::InetdPtyArgDropped => "InetdPtyArgDropped", UrpMut::InetdAddDropped => "InetdAddDropped",
            UrpMut::InetdDropDropped => "InetdDropDropped",
            UrpMut::MwGateDropped => "MwGateDropped", UrpMut::MwExecDropped => "MwExecDropped",
            UrpMut::GettyGateDropped => "GettyGateDropped", UrpMut::GettyArgvDropped => "GettyArgvDropped",
            UrpMut::InetdBaseDropped => "InetdBaseDropped", UrpMut::InetdGateDropped => "InetdGateDropped",
            UrpMut::InetdProgDropped => "InetdProgDropped", UrpMut::InetdArgvDropped => "InetdArgvDropped",
            UrpMut::RcDefaultFlipped => "RcDefaultFlipped", UrpMut::RcNormDropped => "RcNormDropped",
            UrpMut::RcKeyDropped => "RcKeyDropped", UrpMut::RcResultFlipped => "RcResultFlipped",
            UrpMut::RcConfFieldDropped => "RcConfFieldDropped",
        }
    }
    pub fn family(self) -> &'static str {
        match self {
            UrpMut::Clean => "clean",
            UrpMut::FreeLabelReverted | UrpMut::FreeMacroDropped | UrpMut::FreeIncludeDropped
            | UrpMut::FreeInlineLiteral => "free_label",
            UrpMut::MetaPipeDropped | UrpMut::MetaLineendDropped | UrpMut::MetaStrchrDropped
            | UrpMut::ArgvScanDropped | UrpMut::WatchShellDropped | UrpMut::WatchXDropped
            | UrpMut::JoinSepDropped | UrpMut::JoinCapDropped | UrpMut::JoinNulDropped => "watch_meta",
            UrpMut::TtyRangeDropped | UrpMut::TtyDigitDropped | UrpMut::TtyEnvDropped
            | UrpMut::MwLineDropped | UrpMut::MwKeyDropped | UrpMut::MwAddDropped
            | UrpMut::MwDelDropped | UrpMut::GettyNameDropped | UrpMut::GettyWriteDropped
            | UrpMut::GettyDelDropped | UrpMut::UtUpdateDropped | UrpMut::UtPtyDigitDropped
            | UrpMut::UtPtyBoundDropped | UrpMut::UtAppendModeDropped | UrpMut::UtDropZeroDropped
            | UrpMut::InetdPtyArgDropped | UrpMut::InetdAddDropped | UrpMut::InetdDropDropped => "utmp_lifecycle",
            UrpMut::MwGateDropped | UrpMut::MwExecDropped | UrpMut::GettyGateDropped
            | UrpMut::GettyArgvDropped | UrpMut::InetdBaseDropped | UrpMut::InetdGateDropped
            | UrpMut::InetdProgDropped | UrpMut::InetdArgvDropped => "login_gate",
            UrpMut::RcDefaultFlipped | UrpMut::RcNormDropped | UrpMut::RcKeyDropped
            | UrpMut::RcResultFlipped | UrpMut::RcConfFieldDropped => "rc_login",
        }
    }
    fn index(self) -> usize {
        if self == UrpMut::Clean { return 0; }
        URP_MUTATIONS.iter().position(|m| *m == self).unwrap_or(0) + 1
    }
}

fn build_for_urp(mode: UrpMut) -> Result<&'static UrpBuild, String> {
    static B: OnceLock<Vec<OnceLock<Result<UrpBuild, String>>>> = OnceLock::new();
    let b = B.get_or_init(|| (0..=URP_MUTATIONS.len()).map(|_| OnceLock::new()).collect());
    b[mode.index()].get_or_init(|| build(mode)).as_ref().map_err(|e| e.clone())
}

// ---- run -----------------------------------------------------------------
#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct UrpRun { pub passed: bool, pub failure_signature: Option<String>, pub transcript_sha: String }

pub fn run_urp(case: &URPCase, mode: UrpMut) -> Result<UrpRun, String> {
    if !pins_ok() { return Err("userland_polish_contract: source pins do not hold".into()); }
    if !case.in_support() { return Err("userland_polish_contract: case out of support".into()); }
    let build = build_for_urp(mode)?;
    let mut failures: Vec<String> = Vec::new();
    let got: Vec<String> = case.inputs.iter().map(|i| model_line(build, i)).collect();
    for (i, inp) in case.inputs.iter().enumerate() {
        let e = expected_line(inp);
        if e != got[i] { failures.push(format!("urp:line{i}:exp={e}:got={}", got[i])); }
    }
    let transcript = format!("mode={}\n{}", mode.tag(), got.join("\n"));
    Ok(UrpRun {
        passed: failures.is_empty(),
        failure_signature: failures.first().cloned(),
        transcript_sha: crate::sha256::sha256_hex(transcript.as_bytes()),
    })
}
pub fn run_urp_clean(case: &URPCase, _mutate: bool) -> Result<UrpRun, String> { run_urp(case, UrpMut::Clean) }
pub fn urp_witness_case() -> URPCase { URPCase { inputs: crate::case::urp_witness_inputs() } }
#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct UrpMutantAudit { pub mutant: String, pub family: String, pub killed: bool, pub killed_by: String }
fn urp_sig_kind(killed_by: &str) -> String {
    if killed_by == "survived" { "survived".to_string() }
    else if killed_by.starts_with("build-error:") { "build-error".to_string() }
    else { killed_by.split(':').nth(1).unwrap_or("fail").to_string() }
}
pub fn urp_audit_line(a: &UrpMutantAudit) -> String {
    format!("urp: mutation {} killed={} sig={}", a.mutant, a.killed, urp_sig_kind(&a.killed_by))
}
pub fn urp_mutation_audit() -> Vec<UrpMutantAudit> {
    static A: OnceLock<Vec<UrpMutantAudit>> = OnceLock::new();
    A.get_or_init(|| {
        let case = urp_witness_case();
        URP_MUTATIONS.iter().map(|&m| {
            let (killed, by) = match run_urp(&case, m) {
                Ok(r) if !r.passed => (true, r.failure_signature.unwrap_or_else(|| "witness".into())),
                Ok(_) => (false, "survived".to_string()),
                Err(e) => (true, format!("build-error:{e}")),
            };
            UrpMutantAudit { mutant: m.tag().to_string(), family: m.family().to_string(), killed, killed_by: by }
        }).collect()
    }).clone()
}
pub fn write_audit_json(audit: &[UrpMutantAudit], path: &Path) -> Result<(), String> {
    let s = serde_json::to_string_pretty(audit).map_err(|e| e.to_string())?;
    std::fs::write(path, s).map_err(|e| e.to_string())
}
#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn clean_witness_passes() {
        let case = urp_witness_case();
        assert!(case.in_support());
        let r = run_urp(&case, UrpMut::Clean).expect("run");
        assert!(r.passed, "clean witness failed: {:?}", r.failure_signature);
    }
    #[test]
    fn mutations_all_killed_with_audit() {
        clean_witness_passes();
        let audit = urp_mutation_audit();
        assert_eq!(audit.len(), URP_MUTATIONS.len());
        for a in &audit {
            eprintln!("{}", urp_audit_line(a));
            assert!(a.killed, "mutation {} survived ({})", a.mutant, a.killed_by);
            assert!(!a.killed_by.starts_with("build-error:"), "{} build-error kill: {}", a.mutant, a.killed_by);
            assert!(!a.killed_by.starts_with("urp:struct:"), "{} struct-only kill: {}", a.mutant, a.killed_by);
        }
        let families: BTreeSet<&str> = audit.iter().map(|a| a.family.as_str()).collect();
        assert!(families.len() >= 5, "families: {families:?}");
    }
    #[test]
    fn shrink_candidates_bounded_and_strict() {
        let small = URPCase { inputs: vec![
            URPInput { kind: 2, p0: 3, p1: 0, p2: 0, p3: 0, p4: 0, p5: 0, p6: 0, p7: 0 },
            URPInput { kind: 3, p0: 4, p1: 0, p2: 0, p3: 0, p4: 0, p5: 0, p6: 0, p7: 0 },
        ]};
        let cands = crate::case::urp_shrink_candidates(&small);
        assert!(!cands.is_empty() && cands.len() <= 16, "{} candidates", cands.len());
        let big = urp_witness_case();
        for cand in crate::case::urp_shrink_candidates(&big) {
            assert_ne!(cand, big);
            assert!(cand.size() < big.size(), "not smaller: {cand:?}");
        }
    }
}

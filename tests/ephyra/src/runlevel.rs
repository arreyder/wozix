//! P5.1 Unix runlevels slice (A2-1127, ROCK-P2). Compiles the **real**
//! `apps/maux/rc_conf.h` from the A2-1114 tree (`c6956ef`) with the host
//! gcc and drives its runlevel contract:
//!
//! * `/etc/rc.conf` `DEFAULT_RUNLEVEL=1|2|3` selects a preset
//!   (1 = vidmode only, 2 = + dmesg, 3 = + timesync and the network /
//!   background daemons), and an explicit `ENABLE_<SVC>` always wins.
//! * Boot args (`/boot/cmdline`) `runlevel=<1|2|3>` / `single` override
//!   the default for one boot; later words win; a malformed
//!   `runlevel=` word makes the caller fall back to `DEFAULT_RUNLEVEL`
//!   rather than guess (`service.c::boot_runlevel`).
//!
//! The Rust side renders each case to rc.conf + cmdline text and checks
//! the C answers against its own transcription of the same rules. The
//! deliberate mutation patches a temp copy of `rc_conf.h`
//! (`return level >= 2` -> `>= 3`, the dmesg preset) so level 2 without
//! an explicit override diverges (`runlevel:enables`), deterministically.

use crate::case::RunlevelCase;
use serde::{Deserialize, Serialize};
use std::io::Write;
use std::path::{Path, PathBuf};
use std::process::{Command, Stdio};
use std::sync::OnceLock;

pub const SERVICES: [&str; 7] = [
    "dmesg", "timesync", "inetd", "crond", "netd", "httpd", "gopherd",
];

/// `rc_conf.h` from the read-only A2-1114 worktree: `$A2_RUNLEVEL_RC_CONF`
/// first, then the sibling tree.
pub const RCCONF_REV: &str = "99ae8dd86ead0cc721777579249b5e341b50856b";
fn rcconf_files() -> Vec<crate::pin_tree::PinFile<'static>> {
    use crate::pin_tree::PinFile;
    vec![
        PinFile { rel: "apps/maux/rc_conf.h", sha: "4a4fc1b70e3f26f5ae3d99c612b45c835355728bbb469c8eac7c594d478f2439" },
    ]
}
pub fn rcconf_tree() -> Result<PathBuf, String> {
    let mut cands = Vec::new();
    if let Ok(p) = std::env::var("A2_RCCONF_TREE") { cands.push(PathBuf::from(p)); }
    let root = crate::driver::root();
    if let Some(parent) = root.parent() { cands.push(parent.join("a2-1114")); }
    cands.push(root);
    crate::pin_tree::resolve_pinned_tree(&cands, RCCONF_REV, &rcconf_files())
}
pub fn rcconf_pins(tree: &Path) -> Vec<(&'static str, bool)> {
    vec![
        ("apps/maux/rc_conf.h sha", crate::sha256::sha256_hex(&std::fs::read(tree.join("apps/maux/rc_conf.h")).unwrap_or_default()) == "4a4fc1b70e3f26f5ae3d99c612b45c835355728bbb469c8eac7c594d478f2439"),
    ]
}
pub fn rc_conf_path() -> Result<PathBuf, String> {
    if let Ok(p) = std::env::var("A2_RUNLEVEL_RC_CONF") {
        let p = PathBuf::from(p);
        if p.exists() { return Ok(p); }
        return Err(format!("A2_RUNLEVEL_RC_CONF={} does not exist", p.display()));
    }
    Ok(rcconf_tree()?.join("apps/maux/rc_conf.h"))
}

const HARNESS_C: &str = r#"
#define SERVICE_HOST
#include <stdio.h>
#include <string.h>
#include "rc_conf.h"
int main(void)
{
    static char conf[1 << 16];
    static char cmd[4096];
    char line[8192];
    size_t n = 0, l;

    cmd[0] = '\0';
    if (fgets(line, sizeof line, stdin)) {
        if (strncmp(line, "CMDLINE", 7) == 0) {
            const char *p = line + 7;
            if (*p == ' ')
                ++p;
            l = strlen(p);
            if (l && p[l - 1] == '\n')
                --l;
            if (l >= sizeof cmd)
                l = sizeof cmd - 1;
            memcpy(cmd, p, l);
            cmd[l] = '\0';
        } else {
            l = strlen(line);
            memcpy(conf + n, line, l);
            n += l;
        }
    }
    while (fgets(line, sizeof line, stdin)) {
        l = strlen(line);
        if (n + l >= sizeof conf)
            break;
        memcpy(conf + n, line, l);
        n += l;
    }
    conf[n] = '\0';
    struct rc_conf c;
    int rc = rc_conf_parse(conf, &c);
    int lvl = c.default_runlevel;
    int br = rc_parse_boot_runlevel(cmd, &lvl);
    if (br != 0)
        lvl = c.default_runlevel;
    printf("rc=%d br=%d level=%d default=%d dmesg=%d timesync=%d inetd=%d "
           "crond=%d netd=%d httpd=%d gopherd=%d\n",
           rc, br, lvl, c.default_runlevel,
           rc_enabled_at(&c, lvl, "dmesg"),
           rc_enabled_at(&c, lvl, "timesync"),
           rc_enabled_at(&c, lvl, "inetd"),
           rc_enabled_at(&c, lvl, "crond"),
           rc_enabled_at(&c, lvl, "netd"),
           rc_enabled_at(&c, lvl, "httpd"),
           rc_enabled_at(&c, lvl, "gopherd"));
    return 0;
}
"#;

fn gcc_bin() -> String {
    std::env::var("A2_GCC").unwrap_or_else(|_| "gcc".to_string())
}

fn build_driver(tag: &str, header: &Path) -> Result<PathBuf, String> {
    let dir = crate::tmp::track_path(std::env::temp_dir().join(format!("a2ephyra-runlevel-{}-{tag}", std::process::id())));
    std::fs::create_dir_all(&dir).map_err(|e| format!("runlevel dir: {e}"))?;
    let src = dir.join("harness.c");
    std::fs::write(&src, HARNESS_C).map_err(|e| format!("write harness: {e}"))?;
    let exe = dir.join("runlevel");
    let out = Command::new(gcc_bin())
        .args(["-std=c99", "-Wall", "-Wextra", "-DSERVICE_HOST", "-O1"])
        .arg("-I")
        .arg(header.parent().unwrap_or(Path::new(".")))
        .arg(&src)
        .arg("-o")
        .arg(&exe)
        .output()
        .map_err(|e| format!("spawn gcc: {e}"))?;
    if !out.status.success() {
        return Err(format!(
            "gcc runlevel driver failed: {}",
            String::from_utf8_lossy(&out.stderr).chars().take(800).collect::<String>()
        ));
    }
    Ok(exe)
}

/// The mutation: dmesg's preset threshold (`return level >= 2;`) becomes
/// `>= 3`, so level 2 without an explicit override diverges.
fn mutated_header(header: &Path) -> Result<PathBuf, String> {
    let text = std::fs::read_to_string(header)
        .map_err(|e| format!("read {}: {e}", header.display()))?;
    let needle = "return level >= 2;";
    if text.matches(needle).count() != 1 {
        return Err(format!(
            "mutation site: expected exactly one `{needle}`, found {}",
            text.matches(needle).count()
        ));
    }
    let patched = text.replace(needle, "return level >= 3;");
    let dir = crate::tmp::track_path(std::env::temp_dir().join(format!("a2ephyra-runlevel-mut-{}", std::process::id())));
    std::fs::create_dir_all(&dir).map_err(|e| format!("mut dir: {e}"))?;
    let out = dir.join("rc_conf.h");
    std::fs::write(&out, patched).map_err(|e| format!("write patched header: {e}"))?;
    Ok(out)
}

fn exe(clean: bool) -> Result<&'static PathBuf, String> {
    static CLEAN: OnceLock<Result<PathBuf, String>> = OnceLock::new();
    static MUT: OnceLock<Result<PathBuf, String>> = OnceLock::new();
    let cell = if clean { &CLEAN } else { &MUT };
    cell.get_or_init(|| {
        let header = rc_conf_path()?;
        let header = if clean { header } else { mutated_header(&header)? };
        build_driver(if clean { "clean" } else { "mut" }, &header)
    })
    .as_ref()
    .map_err(|e| e.clone())
}

/// Render the case as the rc.conf text the service manager reads.
pub fn render_conf(case: &RunlevelCase) -> String {
    let mut s = String::new();
    s.push_str(&format!("DEFAULT_RUNLEVEL={}\n", case.default_runlevel));
    for (i, name) in SERVICES.iter().enumerate() {
        match case.enable[i] {
            0 => s.push_str(&format!("ENABLE_{}=no\n", name.to_uppercase())),
            1 => s.push_str(&format!("ENABLE_{}=yes\n", name.to_uppercase())),
            _ => {}
        }
    }
    s
}

/// Render the `/boot/cmdline` text.
pub fn render_cmdline(case: &RunlevelCase) -> String {
    let mut words: Vec<String> = Vec::new();
    for c in &case.cmdline {
        words.push(match c {
            crate::case::Cmd::Single => "single".to_string(),
            crate::case::Cmd::Runlevel(n) => format!("runlevel={n}"),
            crate::case::Cmd::Bad => "runlevel=x".to_string(),
            crate::case::Cmd::Other => "quiet".to_string(),
        });
    }
    words.join(" ")
}

/// The boot-effective level, or `None` when a malformed runlevel word
/// forces the `DEFAULT_RUNLEVEL` fallback (the real parser returns -1).
pub fn boot_level_model(case: &RunlevelCase) -> Option<u8> {
    let mut level = None;
    for c in &case.cmdline {
        match c {
            crate::case::Cmd::Single => level = Some(1),
            crate::case::Cmd::Runlevel(n) if (1..=3).contains(n) => level = Some(*n),
            crate::case::Cmd::Runlevel(_) | crate::case::Cmd::Bad => return None,
            crate::case::Cmd::Other => {}
        }
    }
    Some(level.unwrap_or(case.default_runlevel))
}

/// Preset enable for a service at a level (the `rc_runlevel_preset`
/// table; index into `SERVICES`).
pub fn preset(level: u8, svc: usize) -> bool {
    if svc == 0 {
        level >= 2
    } else {
        level >= 3
    }
}

/// Effective enable: explicit override wins, else the preset.
pub fn effective(case: &RunlevelCase, svc: usize, level: u8) -> bool {
    match case.enable[svc] {
        0 => false,
        1 => true,
        _ => preset(level, svc),
    }
}

#[derive(Clone, Debug, Default, Serialize, Deserialize)]
pub struct RunlevelChecks {
    /// The rendered rc.conf parses (`rc_conf_parse` returned 0).
    pub rc_ok: bool,
    /// The boot-level resolution matches the model (override or fallback).
    pub boot_level: bool,
    /// Every boot-effective ENABLE_* matches the model.
    pub enables: bool,
    /// Two identical runs of the real parser agree (including the raw line).
    pub replay_identical: bool,
}

#[derive(Clone, Debug, Serialize, Deserialize)]
pub struct RunlevelResult {
    pub passed: bool,
    pub failure_signature: Option<String>,
    pub checks: RunlevelChecks,
    pub level: u8,
    pub enables: Vec<bool>,
    pub status_line: String,
}

fn parse_driver(line: &str) -> Option<(i32, i32, u8, u8, Vec<bool>)> {
    let mut rc = None;
    let mut br = None;
    let mut level = None;
    let mut default = None;
    let mut enables = Vec::new();
    for tok in line.split_whitespace() {
        let (k, v) = tok.split_once('=')?;
        let n: i32 = v.parse().ok()?;
        match k {
            "rc" => rc = Some(n),
            "br" => br = Some(n),
            "level" => level = Some(n as u8),
            "default" => default = Some(n as u8),
            name if SERVICES.contains(&name) => enables.push(n != 0),
            _ => {}
        }
    }
    Some((rc?, br?, level?, default?, enables))
}

pub fn run_runlevel(case: &RunlevelCase, mutate: bool) -> Result<RunlevelResult, String> {
    if !case.in_support() {
        return Err("runlevel case out of support".into());
    }
    let bin = exe(!mutate).map_err(|e| e.clone())?;
    let input = format!("CMDLINE {}\n{}", render_cmdline(case), render_conf(case));
    let run = |input: &str| -> Result<String, String> {
        let mut child = Command::new(bin)
            .stdin(Stdio::piped())
            .stdout(Stdio::piped())
            .stderr(Stdio::piped())
            .spawn()
            .map_err(|e| format!("spawn runlevel driver: {e}"))?;
        child
            .stdin
            .as_mut()
            .ok_or("no stdin")?
            .write_all(input.as_bytes())
            .map_err(|e| format!("write driver stdin: {e}"))?;
        let out = child.wait_with_output().map_err(|e| format!("driver wait: {e}"))?;
        if !out.status.success() {
            return Err(format!(
                "runlevel driver failed: {}",
                String::from_utf8_lossy(&out.stderr).chars().take(400).collect::<String>()
            ));
        }
        Ok(String::from_utf8_lossy(&out.stdout).trim().to_string())
    };
    let line = run(&input)?;
    let line2 = run(&input)?;
    let (rc, _br, level, _default, enables) =
        parse_driver(&line).ok_or_else(|| format!("driver output unparsable: {line}"))?;

    let want_level = boot_level_model(case).unwrap_or(case.default_runlevel);
    let want_enables: Vec<bool> = (0..SERVICES.len()).map(|i| effective(case, i, want_level)).collect();
    let checks = RunlevelChecks {
        rc_ok: rc == 0,
        boot_level: level == want_level,
        enables: enables == want_enables,
        replay_identical: line == line2,
    };
    let order: [(&'static str, bool); 4] = [
        ("rc_ok", checks.rc_ok),
        ("boot_level", checks.boot_level),
        ("enables", checks.enables),
        ("replay", checks.replay_identical),
    ];
    let sig = order
        .iter()
        .find(|(_, ok)| !*ok)
        .map(|(n, _)| format!("runlevel:{n}"));
    Ok(RunlevelResult {
        passed: sig.is_none(),
        failure_signature: sig,
        checks,
        level,
        enables,
        status_line: line,
    })
}

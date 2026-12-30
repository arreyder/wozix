//! P4.6 `doas` slice (A2-1128, ROCK-P2). Compiles the **real**
//! `apps/maux/doas_core.h` from the A2-1114 tree (`c6956ef`) with the
//! host gcc and drives its `/etc/doas.conf` parser and rule matcher:
//!
//! * `doas_parse` per line: `permit [nopass] <user|:group> [as <target>]
//!   [cmd <path>]` / `deny <user|:group> [as <target>] [cmd <path>]`,
//!   comments and blanks skipped, everything else malformed (-1).
//! * `doas_match`: subject (user exact, or group membership), target
//!   (empty = any), cmd (empty = any, full path or base name).
//! * `doas_first`: the FIRST matching rule decides; no match denies
//!   (`doas.c` then requires a password unless the rule says `nopass`).
//!
//! NOTE: the A2-1128 dispatch text says "last-match-wins"; the shipped
//! contract (doas_core.h header comment, `doas_first`, `doas.c`, and
//! `doas_host_test.c`) is first-match-wins, like OpenBSD doas. The slice
//! verifies the shipping contract and the mutation flips `doas_first` to
//! last-match so the precedence check is exercised.
//!
//! The Rust side renders each case to conf lines + a request, parses the
//! same lines with its own transcription, and checks every line result,
//! every rule field, the first-match index, the resulting decision
//! (action + nopass), the total match count, and a 2x identical replay.

use crate::case::{DoasCase, DoasLine, DoasRuleCase};
use serde::{Deserialize, Serialize};
use std::io::Write;
use std::path::{Path, PathBuf};
use std::process::{Command, Stdio};
use std::sync::OnceLock;

/// `doas_core.h` from the read-only A2-1114 worktree: `$A2_DOAS_CORE`
/// first, then the sibling tree.
pub const DOAS_REV: &str = "5c6703424d4db31dd5519d388da7cd4e0f71995d";
pub const DOAS_SHA: &str = "9d9eda47076ca8c82fab428e4530157e4d200a16b185f786fed717b9efeb3729";
fn doas_files() -> Vec<crate::pin_tree::PinFile<'static>> {
    use crate::pin_tree::PinFile;
    vec![PinFile { rel: "apps/maux/doas_core.h", sha: DOAS_SHA }]
}
pub fn doas_tree() -> Result<PathBuf, String> {
    let mut cands = Vec::new();
    if let Ok(p) = std::env::var("A2_DOAS_TREE") { cands.push(PathBuf::from(p)); }
    let root = crate::driver::root();
    if let Some(parent) = root.parent() { cands.push(parent.join("a2-1114")); }
    cands.push(root);
    crate::pin_tree::resolve_pinned_tree(&cands, DOAS_REV, &doas_files())
}
pub fn doas_pins(tree: &Path) -> Vec<(&'static str, bool)> {
    vec![("apps/maux/doas_core.h sha", crate::sha256::sha256_hex(&std::fs::read(tree.join("apps/maux/doas_core.h")).unwrap_or_default()) == DOAS_SHA)]
}

pub const DOAS_PATH: &str = "apps/maux/doas_core.h";
pub fn doas_core_path() -> Result<PathBuf, String> {
    if let Ok(p) = std::env::var("A2_DOAS_CORE_H") {
        let p = PathBuf::from(p);
        if p.exists() { return Ok(p); }
        return Err(format!("A2_DOAS_CORE_H={} does not exist", p.display()));
    }
    Ok(doas_tree()?.join(DOAS_PATH))
}

const HARNESS_C: &str = r#"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "doas_core.h"

int main(void)
{
    static char line[1024];
    static char gbuf[8][DOAS_SUBJ_MAX];
    const char *groups[8];
    static struct doas_rule rules[DOAS_RULES];
    char user[DOAS_SUBJ_MAX], target[DOAS_SUBJ_MAX], cmd[DOAS_CMD_MAX];
    int ngroups = 0, k, bad = 0, lineno = 0, nrules = 0, i, nmatch = 0, idx;

    if (!fgets(line, sizeof line, stdin))
        return 2;
    {
        char *tok = strtok(line, " \t\r\n");
        if (!tok || strcmp(tok, "R"))
            return 2;
        tok = strtok(NULL, " \t\r\n");
        if (!tok || strlen(tok) >= sizeof user)
            return 2;
        strcpy(user, tok);
        tok = strtok(NULL, " \t\r\n");
        if (!tok || strlen(tok) >= sizeof target)
            return 2;
        strcpy(target, tok);
        tok = strtok(NULL, " \t\r\n");
        if (!tok || strlen(tok) >= sizeof cmd)
            return 2;
        strcpy(cmd, tok);
        tok = strtok(NULL, " \t\r\n");
        if (!tok)
            return 2;
        ngroups = atoi(tok);
        if (ngroups < 0 || ngroups > 8)
            return 2;
        for (k = 0; k < ngroups; k++) {
            tok = strtok(NULL, " \t\r\n");
            if (!tok || strlen(tok) >= DOAS_SUBJ_MAX)
                return 2;
            strcpy(gbuf[k], tok);
            groups[k] = gbuf[k];
        }
    }
    while (fgets(line, sizeof line, stdin)) {
        struct doas_rule r;
        int rc = doas_parse(line, &r);
        if (rc == 0) {
            printf("LINE %d 0 %d %d %d %s %s %s\n", lineno, r.action, r.nopass,
                   r.is_group, r.subject, r.target[0] ? r.target : "-",
                   r.cmd[0] ? r.cmd : "-");
            if (nrules < DOAS_RULES)
                rules[nrules++] = r;
        } else {
            printf("LINE %d %d\n", lineno, rc);
            if (rc < 0)
                bad++;
        }
        lineno++;
    }
    for (i = 0; i < nrules; i++)
        if (doas_match(&rules[i], user, groups, ngroups, target, cmd))
            nmatch++;
    idx = doas_first(rules, nrules, user, groups, ngroups, target, cmd);
    if (idx < 0)
        printf("MATCH -1 deny 0 %d\n", nmatch);
    else
        printf("MATCH %d %s %d %d\n", idx,
               rules[idx].action ? "permit" : "deny", rules[idx].nopass, nmatch);
    (void)bad;
    return 0;
}
"#;

fn gcc_bin() -> String {
    std::env::var("A2_GCC").unwrap_or_else(|_| "gcc".to_string())
}

fn build_driver(tag: &str, header: &Path) -> Result<PathBuf, String> {
    let dir = crate::tmp::track_path(std::env::temp_dir().join(format!("a2ephyra-doas-{}-{tag}", std::process::id())));
    std::fs::create_dir_all(&dir).map_err(|e| format!("doas dir: {e}"))?;
    let src = dir.join("harness.c");
    std::fs::write(&src, HARNESS_C).map_err(|e| format!("write harness: {e}"))?;
    let exe = dir.join("doas_driver");
    let out = Command::new(gcc_bin())
        .args(["-std=c99", "-Wall", "-Wextra", "-O1"])
        .arg("-I")
        .arg(header.parent().unwrap_or(Path::new(".")))
        .arg(&src)
        .arg("-o")
        .arg(&exe)
        .output()
        .map_err(|e| format!("spawn gcc: {e}"))?;
    if !out.status.success() {
        return Err(format!(
            "gcc doas driver failed: {}",
            String::from_utf8_lossy(&out.stderr).chars().take(800).collect::<String>()
        ));
    }
    Ok(exe)
}

/// The mutation: `doas_first` walks the rules backwards (last match
/// wins), the classic precedence inversion.
fn mutated_header(header: &Path) -> Result<PathBuf, String> {
    let text = std::fs::read_to_string(header)
        .map_err(|e| format!("read {}: {e}", header.display()))?;
    let needle = "for (i = 0; i < n; i++)\n        if (doas_match(&rules[i], user, groups, ngroups, target, cmd))\n            return i;";
    if text.matches(needle).count() != 1 {
        return Err(format!(
            "mutation site: expected exactly one doas_first loop, found {}",
            text.matches(needle).count()
        ));
    }
    let patched = text.replace(needle, "for (i = n - 1; i >= 0; i--)\n        if (doas_match(&rules[i], user, groups, ngroups, target, cmd))\n            return i;");
    let dir = crate::tmp::track_path(std::env::temp_dir().join(format!("a2ephyra-doas-mut-{}", std::process::id())));
    std::fs::create_dir_all(&dir).map_err(|e| format!("mut dir: {e}"))?;
    let out = dir.join("doas_core.h");
    std::fs::write(&out, patched).map_err(|e| format!("write patched header: {e}"))?;
    Ok(out)
}

fn exe(clean: bool) -> Result<&'static PathBuf, String> {
    static CLEAN: OnceLock<Result<PathBuf, String>> = OnceLock::new();
    static MUT: OnceLock<Result<PathBuf, String>> = OnceLock::new();
    let cell = if clean { &CLEAN } else { &MUT };
    cell.get_or_init(|| {
        let header = doas_core_path()?;
        let header = if clean { header } else { mutated_header(&header)? };
        build_driver(if clean { "clean" } else { "mut" }, &header)
    })
    .as_ref()
    .map_err(|e| e.clone())
}

/// Render one valid rule line.
pub fn render_rule(r: &DoasRuleCase) -> String {
    let mut s = String::new();
    s.push_str(if r.action == 1 { "permit" } else { "deny" });
    if r.nopass {
        s.push_str(" nopass");
    }
    s.push(' ');
    if r.is_group {
        s.push(':');
    }
    s.push_str(&r.subject);
    if !r.target.is_empty() {
        s.push_str(" as ");
        s.push_str(&r.target);
    }
    if !r.cmd.is_empty() {
        s.push_str(" cmd ");
        s.push_str(&r.cmd);
    }
    s
}

pub const BAD_LINES: [&str; 10] = [
    "allow bob",
    "permit",
    "permit bob as",
    "permit bob foo",
    "deny nopass bob",
    "permit nopass",
    "permit averyveryverylongusernamethatisover24",
    "permit bob as root cmd",
    "permit :",
    "permit :wheel as",
];

pub fn render_conf(case: &DoasCase) -> String {
    let mut s = String::new();
    for line in &case.lines {
        match line {
            DoasLine::Rule(r) => s.push_str(&render_rule(r)),
            DoasLine::Bad(id) => s.push_str(BAD_LINES[*id as usize]),
            DoasLine::Skip => {}
        }
        s.push('\n');
    }
    s
}

pub fn render_request(case: &DoasCase) -> String {
    let mut s = format!(
        "R {} {} {} {}",
        case.user,
        case.target,
        case.cmd,
        case.groups.len()
    );
    for g in &case.groups {
        s.push(' ');
        s.push_str(g);
    }
    s
}

// ---- the transcribed contract (mirrors doas_core.h exactly) ----

#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct ParsedRule {
    pub action: u8,
    pub nopass: bool,
    pub is_group: bool,
    pub subject: String,
    pub target: String,
    pub cmd: String,
}

enum Tok<'a> {
    End,
    Word(&'a str),
    TooLong,
}

fn doas_tok<'a>(p: &mut &'a str, cap: usize) -> Tok<'a> {
    let s: &'a str = *p;
    let b = s.as_bytes();
    let mut i = 0;
    while i < b.len() && (b[i] == b' ' || b[i] == b'\t') {
        i += 1;
    }
    if i >= b.len() || b[i] == b'#' || b[i] == b'\n' || b[i] == b'\r' {
        *p = &s[i..];
        return Tok::End;
    }
    let start = i;
    while i < b.len() && b[i] != b' ' && b[i] != b'\t' && b[i] != b'#' && b[i] != b'\n' && b[i] != b'\r' {
        i += 1;
    }
    let word = &s[start..i];
    *p = &s[i..];
    if word.len() >= cap {
        return Tok::TooLong;
    }
    Tok::Word(word)
}

/// `doas_parse`: `Ok(None)` = comment/blank, `Err(())` = malformed,
/// `Ok(Some(rule))` = a rule.
pub fn parse_line(line: &str) -> Result<Option<ParsedRule>, ()> {
    let mut p = line;
    // doas_parse skips leading whitespace itself; doas_tok would too, but
    // the comment test comes before the first token.
    let b = p.as_bytes();
    let mut i = 0;
    while i < b.len() && (b[i] == b' ' || b[i] == b'\t') {
        i += 1;
    }
    if i >= b.len() || b[i] == b'#' || b[i] == b'\n' || b[i] == b'\r' {
        return Ok(None);
    }
    let mut r = ParsedRule {
        action: 0,
        nopass: false,
        is_group: false,
        subject: String::new(),
        target: String::new(),
        cmd: String::new(),
    };
    let t = match doas_tok(&mut p, 72) {
        Tok::End | Tok::TooLong => return Err(()),
        Tok::Word(w) => w.to_string(),
    };
    if t == "permit" {
        r.action = 1;
    } else if t == "deny" {
        r.action = 0;
    } else {
        return Err(());
    }
    let mut t = match doas_tok(&mut p, 72) {
        Tok::Word(w) => w.to_string(),
        _ => return Err(()),
    };
    if t == "nopass" {
        if r.action == 0 {
            return Err(());
        }
        r.nopass = true;
        t = match doas_tok(&mut p, 72) {
            Tok::Word(w) => w.to_string(),
            _ => return Err(()),
        };
    }
    if let Some(rest) = t.strip_prefix(':') {
        r.is_group = true;
        if rest.is_empty() || rest.len() >= 24 {
            return Err(());
        }
        r.subject = rest.to_string();
    } else {
        if t.len() >= 24 {
            return Err(());
        }
        r.subject = t;
    }
    loop {
        match doas_tok(&mut p, 72) {
            Tok::End => return Ok(Some(r)),
            Tok::TooLong => return Err(()),
            Tok::Word(w) => {
                if w == "as" {
                    if !r.target.is_empty() {
                        return Err(());
                    }
                    let v = match doas_tok(&mut p, 72) {
                        Tok::Word(w) => w.to_string(),
                        _ => return Err(()),
                    };
                    if v.len() >= 24 {
                        return Err(());
                    }
                    r.target = v;
                } else if w == "cmd" {
                    if !r.cmd.is_empty() {
                        return Err(());
                    }
                    let v = match doas_tok(&mut p, 72) {
                        Tok::Word(w) => w.to_string(),
                        _ => return Err(()),
                    };
                    if v.len() >= 72 {
                        return Err(());
                    }
                    r.cmd = v;
                } else {
                    return Err(());
                }
            }
        }
    }
}

pub fn rule_matches(
    r: &ParsedRule,
    user: &str,
    groups: &[String],
    target: &str,
    cmd: &str,
) -> bool {
    if r.is_group {
        if !groups.iter().any(|g| g == &r.subject) {
            return false;
        }
    } else if user != r.subject {
        return false;
    }
    if !r.target.is_empty() && target != r.target {
        return false;
    }
    if !r.cmd.is_empty() {
        let base = cmd.rsplit_once('/').map(|(_, b)| b).unwrap_or(cmd);
        if cmd != r.cmd && base != r.cmd {
            return false;
        }
    }
    true
}

#[derive(Clone, Debug, Default, Serialize, Deserialize)]
pub struct DoasChecks {
    /// Every line's parse result (skip/rule/malformed) matches the model.
    pub parse_lines: bool,
    /// Every parsed rule's fields match the model.
    pub rule_fields: bool,
    /// `doas_first` returns the model's first matching rule.
    pub first_match: bool,
    /// The decision (action + nopass) matches the model (no match = deny).
    pub decision: bool,
    /// The total number of matching rules matches the model.
    pub nmatch: bool,
    /// Two identical driver runs agree.
    pub replay_identical: bool,
}

#[derive(Clone, Debug, Serialize, Deserialize)]
pub struct DoasResult {
    pub passed: bool,
    pub failure_signature: Option<String>,
    pub checks: DoasChecks,
    pub matched: Option<usize>,
    pub action: String,
    pub nopass: bool,
    pub nmatch: usize,
    pub rules: Vec<ParsedRule>,
}

#[derive(Debug, Deserialize)]
struct DriverOut {
    lines: Vec<(usize, i32, Option<ParsedRule>)>,
    matched: Option<usize>,
    action: String,
    nopass: bool,
    nmatch: usize,
}

fn parse_driver(out: &str) -> Option<DriverOut> {
    let mut lines = Vec::new();
    let mut matched = None;
    let mut action = None;
    let mut nopass = None;
    let mut nmatch = None;
    for l in out.lines() {
        let mut it = l.split(' ');
        match it.next()? {
            "LINE" => {
                let idx: usize = it.next()?.parse().ok()?;
                let rc: i32 = it.next()?.parse().ok()?;
                if rc == 0 {
                    let action: u8 = it.next()?.parse().ok()?;
                    let nopass = it.next()? == "1";
                    let is_group = it.next()? == "1";
                    let subject = it.next()?.to_string();
                    let target = it.next()?.to_string();
                    let cmd = it.next()?.to_string();
                    let clean = |s: String| if s == "-" { String::new() } else { s };
                    lines.push((
                        idx,
                        rc,
                        Some(ParsedRule {
                            action,
                            nopass,
                            is_group,
                            subject,
                            target: clean(target),
                            cmd: clean(cmd),
                        }),
                    ));
                } else {
                    lines.push((idx, rc, None));
                }
            }
            "MATCH" => {
                let idx: i32 = it.next()?.parse().ok()?;
                matched = if idx < 0 { None } else { Some(idx as usize) };
                action = Some(it.next()?.to_string());
                nopass = Some(it.next()? == "1");
                nmatch = Some(it.next()?.parse().ok()?);
            }
            _ => return None,
        }
    }
    Some(DriverOut {
        lines,
        matched,
        action: action?,
        nopass: nopass?,
        nmatch: nmatch?,
    })
}

/// The model's view of the case: parsed rules (only valid lines), the
/// per-line results, the first match, the decision and the match count.
pub struct DoasModel {
    pub rules: Vec<ParsedRule>,
    pub line_results: Vec<Result<Option<ParsedRule>, ()>>,
    pub matched: Option<usize>,
    pub action: String,
    pub nopass: bool,
    pub nmatch: usize,
}

pub fn model(case: &DoasCase) -> DoasModel {
    let mut rules = Vec::new();
    let mut line_results = Vec::new();
    for line in &case.lines {
        let res = match line {
            DoasLine::Rule(r) => Ok(Some(ParsedRule {
                action: r.action,
                nopass: r.nopass,
                is_group: r.is_group,
                subject: r.subject.clone(),
                target: r.target.clone(),
                cmd: r.cmd.clone(),
            })),
            DoasLine::Bad(id) => {
                let parsed = parse_line(BAD_LINES[*id as usize]);
                debug_assert!(parsed.is_err());
                parsed
            }
            DoasLine::Skip => Ok(None),
        };
        if let Ok(Some(r)) = &res {
            rules.push(r.clone());
        }
        line_results.push(res);
    }
    let nmatch = rules
        .iter()
        .filter(|r| rule_matches(r, &case.user, &case.groups, &case.target, &case.cmd))
        .count();
    let matched = rules
        .iter()
        .position(|r| rule_matches(r, &case.user, &case.groups, &case.target, &case.cmd));
    let action = match matched {
        Some(i) if rules[i].action == 1 => "permit".to_string(),
        _ => "deny".to_string(),
    };
    let nopass = matched.map(|i| rules[i].nopass).unwrap_or(false);
    DoasModel {
        rules,
        line_results,
        matched,
        action,
        nopass,
        nmatch,
    }
}

pub fn run_doas(case: &DoasCase, mutate: bool) -> Result<DoasResult, String> {
    if !case.in_support() {
        return Err("doas case out of support".into());
    }
    let bin = exe(!mutate).map_err(|e| e.clone())?;
    let input = format!("{}\n{}", render_request(case), render_conf(case));
    let run = |input: &str| -> Result<String, String> {
        let mut child = Command::new(bin)
            .stdin(Stdio::piped())
            .stdout(Stdio::piped())
            .stderr(Stdio::piped())
            .spawn()
            .map_err(|e| format!("spawn doas driver: {e}"))?;
        child
            .stdin
            .as_mut()
            .ok_or("no stdin")?
            .write_all(input.as_bytes())
            .map_err(|e| format!("write driver stdin: {e}"))?;
        let out = child.wait_with_output().map_err(|e| format!("driver wait: {e}"))?;
        if !out.status.success() {
            return Err(format!(
                "doas driver failed: {}",
                String::from_utf8_lossy(&out.stderr).chars().take(400).collect::<String>()
            ));
        }
        Ok(String::from_utf8_lossy(&out.stdout).to_string())
    };
    let out1 = run(&input)?;
    let out2 = run(&input)?;
    let got = parse_driver(&out1).ok_or_else(|| format!("doas driver output unparsable: {out1}"))?;
    let m = model(case);

    let mut parse_lines = got.lines.len() == m.line_results.len();
    let mut rule_fields = true;
    if parse_lines {
        for (i, (idx, rc, rule)) in got.lines.iter().enumerate() {
            if *idx != i {
                parse_lines = false;
                break;
            }
            match &m.line_results[i] {
                Ok(None) => {
                    if *rc != 1 {
                        parse_lines = false;
                    }
                }
                Err(()) => {
                    if *rc != -1 {
                        parse_lines = false;
                    }
                }
                Ok(Some(want)) => {
                    if *rc != 0 || rule.as_ref() != Some(want) {
                        parse_lines = false;
                        rule_fields = false;
                    }
                }
            }
        }
    } else {
        rule_fields = false;
    }
    let rules: Vec<ParsedRule> = got.lines.iter().filter_map(|(_, rc, r)| {
        if *rc == 0 {
            r.clone()
        } else {
            None
        }
    }).collect();
    let checks = DoasChecks {
        parse_lines,
        rule_fields,
        first_match: got.matched == m.matched,
        decision: got.action == m.action && got.nopass == m.nopass,
        nmatch: got.nmatch == m.nmatch,
        replay_identical: out1 == out2,
    };
    let order: [(&'static str, bool); 6] = [
        ("parse", checks.parse_lines),
        ("fields", checks.rule_fields),
        ("first_match", checks.first_match),
        ("decision", checks.decision),
        ("nmatch", checks.nmatch),
        ("replay", checks.replay_identical),
    ];
    let sig = order
        .iter()
        .find(|(_, ok)| !*ok)
        .map(|(n, _)| format!("doas:{n}"));
    Ok(DoasResult {
        passed: sig.is_none(),
        failure_signature: sig,
        checks,
        matched: got.matched,
        action: got.action,
        nopass: got.nopass,
        nmatch: got.nmatch,
        rules,
    })
}

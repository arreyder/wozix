//! A2-1398: `a2-ephyra campaign --help`/`-h` must print usage and exit 0
//! promptly (never launch a discovery campaign), top-level `--help`/`-h`
//! likewise, and unknown campaign flags must fail fast non-zero.

use std::process::{Child, Command, Stdio};
use std::time::{Duration, Instant};

fn run_bounded(args: &[&str], secs: u64) -> (i32, String, Duration) {
    let exe = env!("CARGO_BIN_EXE_a2-ephyra");
    let mut child: Child = Command::new(exe)
        .args(args)
        .stdout(Stdio::piped())
        .stderr(Stdio::piped())
        .spawn()
        .expect("spawn a2-ephyra");
    let start = Instant::now();
    let deadline = Duration::from_secs(secs);
    loop {
        if let Some(status) = child.try_wait().expect("try_wait") {
            let out = child.wait_with_output().expect("wait_with_output");
            let mut text = String::from_utf8_lossy(&out.stdout).into_owned();
            text.push_str(&String::from_utf8_lossy(&out.stderr));
            return (status.code().unwrap_or(-1), text, start.elapsed());
        }
        if start.elapsed() > deadline {
            let _ = child.kill();
            let _ = child.wait();
            panic!("a2-ephyra {args:?} did not exit within {secs}s (campaign launched?)");
        }
        std::thread::sleep(Duration::from_millis(20));
    }
}

#[test]
fn campaign_help_exits_zero_promptly_with_usage() {
    for flags in [&["campaign", "--help"][..], &["campaign", "-h"][..]] {
        let (code, text, elapsed) = run_bounded(flags, 10);
        assert_eq!(code, 0, "a2-ephyra {flags:?} exit code, output: {text}");
        assert!(elapsed < Duration::from_secs(1), "must be <1s, took {elapsed:?}");
        assert!(text.contains("usage: a2-ephyra campaign"), "usage missing: {text}");
        assert!(text.contains("--smoke"), "campaign usage must document --smoke: {text}");
    }
}

#[test]
fn top_level_help_exits_zero_promptly_with_usage() {
    for flags in [&["--help"][..], &["-h"][..]] {
        let (code, text, elapsed) = run_bounded(flags, 10);
        assert_eq!(code, 0, "a2-ephyra {flags:?} exit code, output: {text}");
        assert!(elapsed < Duration::from_secs(1), "must be <1s, took {elapsed:?}");
        assert!(text.contains("usage: a2-ephyra"), "usage missing: {text}");
        assert!(text.contains("campaign"), "top usage must list campaign: {text}");
    }
}

#[test]
fn campaign_unknown_flag_fails_fast_nonzero() {
    for flags in [
        &["campaign", "--bogus"][..],
        &["campaign", "--smoke", "--nope", "3"][..],
        &["campaign", "positional"][..],
        &["campaign", "--cases"][..],
    ] {
        let (code, text, elapsed) = run_bounded(flags, 10);
        assert_ne!(code, 0, "a2-ephyra {flags:?} must fail, output: {text}");
        assert!(elapsed < Duration::from_secs(1), "must fail fast, took {elapsed:?}");
        assert!(text.contains("usage: a2-ephyra campaign"), "usage must print on error: {text}");
    }
}

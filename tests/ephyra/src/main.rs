//! CLI: `run` a property search, `replay` one concrete JSON record twice
//! (the two-replay rule, plan §3.4), or `case` one concrete case.
//!
//! ```text
//! a2-ephyra run    [--seed N] [--tests N] [--direction copyin|copyout] [--mutate]
//! a2-ephyra replay <record.json>
//! a2-ephyra case   <case.json> [--mutate]
//! a2-ephyra b1case <case.json> [--mutate]        (Bank-1 slice, A2-1092)
//! a2-ephyra b1replay <case.json> [--mutate]      (two identical runs or exit 1)
//! a2-ephyra netcase <case.json> [--mutate]     (#8 SLIP case, A2-1096)
//! a2-ephyra netreplay <case.json> [--mutate]   (two identical SLIP runs or exit 1)
//! a2-ephyra diffcase <case.json> [--mutate]    (#6 differential CRC, A2-1093; case = {"data":[...]})
//! a2-ephyra diffreplay <case.json> [--mutate]  (two identical differential runs or exit 1)
//! a2-ephyra proccase <case.json> [--mutate]    (#10 FD sequence case, A2-1094)
//! a2-ephyra propreplay <case.json> [--mutate]  (two identical FD sequence runs or exit 1)
//! a2-ephyra tinycase <case.json> [--mutate]   (#6 tinyfmt {"v":i32,"h":u16}, A2-1100)
//! a2-ephyra tinyreplay <case.json> [--mutate] (two identical tinyfmt runs or exit 1)
//! a2-ephyra b1ccase <case.json> [--mutate]    (P4.10c island, A2-1109)
//! a2-ephyra b1creplay <case.json> [--mutate]   (two identical island runs or exit 1)
//! a2-ephyra kcase <case.json> [--mutate]       (KSTAT_MASK IRQ safety, A2-1109)
//! a2-ephyra kreplay <case.json> [--mutate]     (two identical KSTAT runs or exit 1)
//! a2-ephyra ssccase <case.json> [--mutate]     (SSC high water, A2-1116)
//! a2-ephyra sscreplay <case.json> [--mutate]   (two identical SSC runs or exit 1)
//! a2-ephyra rwcase <case.json> [--mutate]      (RamWorks layout, A2-1121)
//! a2-ephyra rwreplay <case.json> [--mutate]    (two identical layout runs or exit 1)
//! a2-ephyra rcase <case.json> [--mutate]       (P5.1 runlevels, A2-1127)
//! a2-ephyra rreplay <case.json> [--mutate]     (two identical runlevel runs or exit 1)
//! a2-ephyra kmcase <case.json> [--mutate]      (P4.11a kstat_mask, A2-1128)
//! a2-ephyra kmreplay <case.json> [--mutate]    (two identical mask runs or exit 1)
//! a2-ephyra doascase <case.json> [--mutate]    (P4.6 doas rules, A2-1128)
//! a2-ephyra doasreplay <case.json> [--mutate]  (two identical doas runs or exit 1)
//! a2-ephyra zxcase <case.json> [--mutate]      (P3.3/P4.6 ZX02, A2-1130)
//! a2-ephyra zxreplay <case.json> [--mutate]    (two identical zx02 runs or exit 1)
//! a2-ephyra pkcase <case.json> [--mutate]      (P4.7 pkg, A2-1130)
//! a2-ephyra pkreplay <case.json> [--mutate]    (two identical pkg runs or exit 1)
//! a2-ephyra schedcase <case.json> [--mutate]  (#10 spawn/wait/pipe/EAGAIN model, A2-1137)
//! a2-ephyra schedreplay <case.json> [--mutate] (two identical sched runs or exit 1)
//! a2-ephyra guestcov [--slice copy] [--cases N] [--out PATH]
//!     Equal-budget uniform vs edge-biased COPYIN generator comparison
//!     over real a2emu65 --profile coverage (A2-1135); JSON to stdout.
//! a2-ephyra campaign [--cases N] [--smoke] [--seeds a,b] [--out PATH]
//!     [--failure-ticket PATH|--failure-ticket-dir DIR] [--force-failure SLICE]
//!     Bounded discovery over all 9 slices; writes campaign-manifest.json
//!     (default temp dir, never a tracked repo file) and prints its path.
//!     On a failing slice it atomically writes `a2-ci-failure-v1` tickets
//!     (0 files on a green campaign); --force-failure runs one slice under
//!     its mutation control as a deliberate negative control.
//! ```

use a2_ephyra_adapter::b1c::{b1c_artifact_map, run_b1c};
use a2_ephyra_adapter::bank1::run_b1;
use a2_ephyra_adapter::case::{B1Case, B1cCase, CopyCase, DiffCase, Direction, DoasCase, KstatCase, KstatMaskCase, NetCase, PerfCase, PkgCase, ProcCase, RamworksCase, RunlevelCase, SchedCase, CompCase, SscCase, TinyCase, VfsCase, Zx02Plan, copy_gen};
use a2_ephyra_adapter::kstat::{kstat_artifact_map, run_kstat};
use a2_ephyra_adapter::ssc::run_ssc;
use a2_ephyra_adapter::ramworks::run_ramworks;
use a2_ephyra_adapter::runlevel::run_runlevel;
use a2_ephyra_adapter::sched::run_sched;
use a2_ephyra_adapter::comp::run_comp;
use a2_ephyra_adapter::kstat_mask::run_kstat_mask;
use a2_ephyra_adapter::doas::run_doas;
use a2_ephyra_adapter::zx02::run_zx02;
use a2_ephyra_adapter::pkg::run_pkg;
use a2_ephyra_adapter::perf::run_perf;
use a2_ephyra_adapter::net::run_net;
use a2_ephyra_adapter::vfs::run_vfs;
use a2_ephyra_adapter::proc::run_proc;
use a2_ephyra_adapter::diff::{run_diff, run_tiny};
use a2_ephyra_adapter::driver::run_case;
use a2_ephyra_adapter::ticket::{TicketTarget, emit_failure_tickets};
use a2_ephyra_adapter::oracle::{OracleRecord, assert_case};
use ephyra::{Config, check};
use std::sync::Mutex;
use std::time::Duration;

fn arg(args: &[String], flag: &str) -> Option<String> {
    if let Some(w) = args.windows(2).find(|w| w[0] == flag) {
        return Some(w[1].clone());
    }
    let eq = format!("{flag}=");
    args.iter()
        .find_map(|a| a.strip_prefix(&eq).map(|v| v.to_string()))
}

const TOP_USAGE: &str = "usage: a2-ephyra <command> [options]\n\
\nCommands:\n\
  run [--seed N] [--tests N] [--direction copyin|copyout] [--mutate]\n\
  replay <record.json> | case <case.json> [--mutate]\n\
  campaign [--cases N] [--smoke] [--seeds a,b] [--out PATH] [--failure-ticket PATH|--failure-ticket-dir DIR] [--force-failure SLICE]\n\
  guestcov [--slice copy] [--cases N] [--out PATH]\n\
  <slice>case <case.json> [--mutate] (per-slice concrete cases)\n\
\nOptions:\n  -h, --help  Print this usage and exit 0 (also accepted after `campaign`).\n";

const CAMPAIGN_USAGE: &str = "usage: a2-ephyra campaign [--cases N] [--smoke] [--seeds a,b] [--out PATH] [--failure-ticket PATH|--failure-ticket-dir DIR] [--force-failure SLICE]\n\
\nBounded discovery over all registered slices; writes campaign-manifest.json\n(default temp dir, never a tracked repo file) and prints its path.\n\
  --cases N              cases per seed (default 150, ignored with --smoke)\n\
  --smoke                fast tier: 10 cases per seed\n\
  --seeds a,b            comma-separated seeds (default 0xA21100,0xA21101; >=2 required)\n\
  --out PATH             manifest output path\n\
  --failure-ticket PATH  write a2-ci-failure-v1 ticket JSON to PATH on failure\n\
  --failure-ticket-dir DIR  write failure tickets into DIR on failure\n\
  --force-failure SLICE  run one slice under its mutation control (negative control)\n\
  -h, --help             print this usage and exit 0\n";

/// Validate `campaign` arguments (A2-1398): unknown flags and missing
/// flag values fail fast instead of silently launching a full campaign.
fn validate_campaign_args(args: &[String]) -> Result<(), String> {
    const VALUE_FLAGS: [&str; 6] = [
        "--cases",
        "--seeds",
        "--out",
        "--failure-ticket",
        "--failure-ticket-dir",
        "--force-failure",
    ];
    let mut i = 0;
    while i < args.len() {
        let a = &args[i];
        if a == "--smoke" {
            i += 1;
        } else if VALUE_FLAGS.contains(&a.as_str()) {
            if i + 1 >= args.len() {
                return Err(format!("missing value for {a}"));
            }
            i += 2;
        } else if VALUE_FLAGS.iter().any(|f| a.strip_prefix(&format!("{f}=")).is_some()) {
            i += 1;
        } else {
            return Err(format!("unknown campaign argument {a:?}"));
        }
    }
    Ok(())
}

fn main() {
    a2_ephyra_adapter::tmp::disable_core_dumps_self();
    let args: Vec<String> = std::env::args().skip(1).collect();
    if matches!(args.first().map(|s| s.as_str()), Some("--help" | "-h" | "help")) {
        print!("{TOP_USAGE}");
        return;
    }
    let cmd = args.first().map(|s| s.as_str()).unwrap_or("run");
    if cmd != "campaign" && args.iter().skip(1).any(|a| a == "--help" || a == "-h") {
        print!("{TOP_USAGE}");
        return;
    }
    let code = match cmd {
        "run" => cmd_run(&args),
        "replay" => cmd_replay(&args),
        "case" => cmd_case(&args),
        "b1case" => cmd_b1(&args, false),
        "b1replay" => cmd_b1(&args, true),
        "diffcase" => cmd_diff(&args, false),
        "diffreplay" => cmd_diff(&args, true),
        "proccase" => cmd_proc(&args, false),
        "propreplay" => cmd_proc(&args, true),
        "vfscase" => cmd_vfs(&args, false),
        "vfsreplay" => cmd_vfs(&args, true),
        "netcase" => cmd_net(&args, false),
        "netreplay" => cmd_net(&args, true),
        "percase" => cmd_perf(&args, false),
        "perfreplay" => cmd_perf(&args, true),
        "tinycase" => cmd_tiny(&args, false),
        "tinyreplay" => cmd_tiny(&args, true),
        "b1ccase" => cmd_b1c(&args, false),
        "b1creplay" => cmd_b1c(&args, true),
        "kcase" => cmd_kstat(&args, false),
        "kreplay" => cmd_kstat(&args, true),
        "ssccase" => cmd_ssc(&args, false),
        "sscreplay" => cmd_ssc(&args, true),
        "rwcase" => cmd_ramworks(&args, false),
        "rwreplay" => cmd_ramworks(&args, true),
        "rcase" => cmd_runlevel(&args, false),
        "rreplay" => cmd_runlevel(&args, true),
        "kmcase" => cmd_kstat_mask(&args, false),
        "kmreplay" => cmd_kstat_mask(&args, true),
        "doascase" => cmd_doas(&args, false),
        "doasreplay" => cmd_doas(&args, true),
        "zxcase" => cmd_zx02(&args, false),
        "zxreplay" => cmd_zx02(&args, true),
        "pkcase" => cmd_pkg(&args, false),
        "pkreplay" => cmd_pkg(&args, true),
        "schedcase" => cmd_sched(&args, false),
        "schedreplay" => cmd_sched(&args, true),
        "compcase" => cmd_comp(&args, false),
        "compreplay" => cmd_comp(&args, true),
        "campaign" => cmd_campaign(&args),
        "guestcov" => cmd_guestcov(&args),
        other => {
            eprintln!("unknown command {other:?} (expected run|replay|case)");
            2
        }
    };
    std::process::exit(code);
}

fn cmd_run(args: &[String]) -> i32 {
    let seed: u64 = arg(args, "--seed").and_then(|v| v.parse().ok()).unwrap_or(0xA21088);
    let tests: u64 = arg(args, "--tests").and_then(|v| v.parse().ok()).unwrap_or(60);
    let mutate = args.iter().any(|a| a == "--mutate");
    let direction = match arg(args, "--direction").as_deref() {
        Some("copyout") => Direction::CopyOut,
        _ => {
            if arg(args, "--direction").as_deref() == Some("copyin") || arg(args, "--direction").is_none() {
                Direction::CopyIn
            } else {
                eprintln!("--direction must be copyin or copyout");
                return 2;
            }
        }
    };
    let name = if mutate { "copyin_mutation_control" } else if direction == Direction::CopyIn { "copyin_copyout_abi" } else { "copyout_abi" };
    let last_fail: Mutex<Option<CopyCase>> = Mutex::new(None);
    let config = Config::default()
        .name(name)
        .seed(seed)
        .tests(tests)
        .budget(Duration::from_secs(300))
        .timeout(Duration::from_secs(600))
        .failures(2)
        .no_regressions();
    let report = check(&config, copy_gen(direction), |case: CopyCase| {
        // Passing cases cost one driver run. On failure, record the case
        // for the concrete replay record, then re-run through the oracle
        // assertions so Ephyra shrinks under the named signature.
        let res = run_case(&case, mutate).expect("driver run");
        if !res.passed {
            *last_fail.lock().unwrap() = Some(case.clone());
            assert_case(&case, mutate);
        }
    });
    println!("{}", report.to_json());
    if let Some(f) = &report.failure {
        eprintln!("failure: {}", f.message.clone().unwrap_or_default());
        if let Some(case) = last_fail.lock().unwrap().clone() {
            if let Ok(res) = run_case(&case, mutate) {
                let mut rec = OracleRecord::concrete(name, &case, mutate, &res);
                rec.seed = report.seed;
                rec.replay = f
                    .replay
                    .as_ref()
                    .map(|p| format!("{}:{}", p.seed, p.iteration))
                    .unwrap_or_else(|| format!("{}:{}", report.seed, f.iteration));
                rec.iteration = f.iteration;
                println!("{}", rec.to_json());
            }
        }
    }
    if report.passed() { 0 } else { 1 }
}

fn cmd_replay(args: &[String]) -> i32 {
    let Some(path) = args.get(1) else {
        eprintln!("usage: a2-ephyra replay <record.json>");
        return 2;
    };
    let text = match std::fs::read_to_string(path) {
        Ok(t) => t,
        Err(e) => {
            eprintln!("read {path}: {e}");
            return 2;
        }
    };
    let rec: OracleRecord = match serde_json::from_str(&text) {
        Ok(r) => r,
        Err(e) => {
            eprintln!("parse {path}: {e}");
            return 2;
        }
    };
    let mut verdicts = Vec::new();
    for _ in 0..2 {
        match run_case(&rec.case, rec.mutated) {
            Ok(res) => {
                let mut r2 = rec.clone();
                r2.verdict = if res.passed { "pass".into() } else { "fail".into() };
                r2.failure_signature = res.failure_signature.clone();
                r2.cycles = res.cycles;
                r2.checks = res.checks.clone();
                r2.status_line = res.status_line.clone();
                println!("{}", r2.to_json());
                verdicts.push((r2.verdict.clone(), r2.failure_signature.clone(), r2.cycles));
            }
            Err(e) => {
                eprintln!("replay driver error: {e}");
                return 1;
            }
        }
    }
    // Two-replay rule: identical verdict, signature, and cycle count.
    if verdicts.len() == 2 && verdicts[0] == verdicts[1] {
        0
    } else {
        eprintln!("replay divergence: {verdicts:?}");
        1
    }
}

fn cmd_case(args: &[String]) -> i32 {
    let Some(path) = args.get(1) else {
        eprintln!("usage: a2-ephyra case <case.json> [--mutate]");
        return 2;
    };
    let text = match std::fs::read_to_string(path) {
        Ok(t) => t,
        Err(e) => {
            eprintln!("read {path}: {e}");
            return 2;
        }
    };
    let case: CopyCase = match serde_json::from_str(&text) {
        Ok(c) => c,
        Err(e) => {
            eprintln!("parse {path}: {e}");
            return 2;
        }
    };
    let mutate = args.iter().any(|a| a == "--mutate");
    match run_case(&case, mutate) {
        Ok(res) => {
            let prop = match case.direction {
                Direction::CopyIn => "copyin_copyout_abi",
                Direction::CopyOut => "copyout_abi",
            };
            println!("{}", OracleRecord::concrete(prop, &case, mutate, &res).to_json());
            if res.passed { 0 } else { 1 }
        }
        Err(e) => {
            eprintln!("driver error: {e}");
            1
        }
    }
}

fn cmd_b1(args: &[String], replay: bool) -> i32 {
    let Some(path) = args.get(1) else {
        eprintln!("usage: a2-ephyra b1case <case.json> [--mutate]");
        return 2;
    };
    let text = match std::fs::read_to_string(path) {
        Ok(t) => t,
        Err(e) => {
            eprintln!("read {path}: {e}");
            return 2;
        }
    };
    let case: B1Case = match serde_json::from_str(&text) {
        Ok(c) => c,
        Err(e) => {
            eprintln!("parse {path}: {e}");
            return 2;
        }
    };
    let mutate = args.iter().any(|a| a == "--mutate");
    let one = |case: &B1Case| match run_b1(case, mutate) {
        Ok(res) => {
            let mut v = serde_json::to_value(&res).expect("b1 result serializes");
            v["case"] = serde_json::to_value(case).expect("b1 case serializes");
            v["mutated"] = serde_json::Value::Bool(mutate);
            v["artifacts"] = serde_json::to_value(a2_ephyra_adapter::bank1::bank1_artifact_map())
                .expect("artifact map serializes");
            println!("{v}");
            Some(res)
        }
        Err(e) => {
            eprintln!("driver error: {e}");
            None
        }
    };
    match one(&case) {
        None => 1,
        Some(first) if !replay => {
            if first.passed { 0 } else { 1 }
        }
        Some(first) => match one(&case) {
            Some(second)
                if second.passed == first.passed
                    && second.failure_signature == first.failure_signature
                    && second.cycles == first.cycles
                    && second.res == first.res =>
            {
                0
            }
            _ => {
                eprintln!("b1 replay divergence");
                1
            }
        },
    }
}

fn cmd_diff(args: &[String], replay: bool) -> i32 {
    let Some(path) = args.get(1) else {
        eprintln!("usage: a2-ephyra diffcase <case.json> [--mutate]");
        return 2;
    };
    let text = match std::fs::read_to_string(path) {
        Ok(t) => t,
        Err(e) => {
            eprintln!("read {path}: {e}");
            return 2;
        }
    };
    let case: DiffCase = match serde_json::from_str(&text) {
        Ok(c) => c,
        Err(e) => {
            eprintln!("parse {path}: {e}");
            return 2;
        }
    };
    let mutate = args.iter().any(|a| a == "--mutate");
    let one = |case: &DiffCase| match run_diff(case, mutate) {
        Ok(res) => {
            let mut v = serde_json::to_value(&res).expect("diff result serializes");
            v["case"] = serde_json::to_value(case).expect("diff case serializes");
            v["mutated"] = serde_json::Value::Bool(mutate);
            v["artifacts"] = serde_json::to_value(a2_ephyra_adapter::diff::diff_artifact_map())
                .expect("artifact map serializes");
            println!("{v}");
            Some(res)
        }
        Err(e) => {
            eprintln!("driver error: {e}");
            None
        }
    };
    match one(&case) {
        None => 1,
        Some(first) if !replay => {
            if first.passed { 0 } else { 1 }
        }
        Some(first) => match one(&case) {
            Some(second)
                if second.passed == first.passed
                    && second.failure_signature == first.failure_signature
                    && second.slip_host == first.slip_host
                    && second.slip_llvm_c == first.slip_llvm_c
                    && second.slip_llvm_asm == first.slip_llvm_asm
                    && second.slip_cc65 == first.slip_cc65
                    && second.ppp_asm == first.ppp_asm =>
            {
                0
            }
            _ => {
                eprintln!("diff replay divergence");
                1
            }
        },
    }
}

fn cmd_proc(args: &[String], replay: bool) -> i32 {
    let Some(path) = args.get(1) else {
        eprintln!("usage: a2-ephyra proccase <case.json> [--mutate]");
        return 2;
    };
    let text = match std::fs::read_to_string(path) {
        Ok(t) => t,
        Err(e) => {
            eprintln!("read {path}: {e}");
            return 2;
        }
    };
    let case: ProcCase = match serde_json::from_str(&text) {
        Ok(c) => c,
        Err(e) => {
            eprintln!("parse {path}: {e}");
            return 2;
        }
    };
    let mutate = args.iter().any(|a| a == "--mutate");
    let one = |case: &ProcCase| match run_proc(case, mutate) {
        Ok(res) => {
            let mut v = serde_json::to_value(&res).expect("proc result serializes");
            v["case"] = serde_json::to_value(case).expect("proc case serializes");
            v["mutated"] = serde_json::Value::Bool(mutate);
            v["artifacts"] = serde_json::to_value(a2_ephyra_adapter::proc::proc_artifact_map())
                .expect("artifact map serializes");
            println!("{v}");
            Some(res)
        }
        Err(e) => {
            eprintln!("driver error: {e}");
            None
        }
    };
    match one(&case) {
        None => 1,
        Some(first) if !replay => {
            if first.passed { 0 } else { 1 }
        }
        Some(first) => match one(&case) {
            Some(second)
                if second.passed == first.passed
                    && second.failure_signature == first.failure_signature
                    && second.cycles == first.cycles
                    && second.op_results == first.op_results
                    && second.final_cols == first.final_cols =>
            {
                0
            }
            _ => {
                eprintln!("proc replay divergence");
                1
            }
        },
    }
}

fn cmd_vfs(args: &[String], replay: bool) -> i32 {
    let Some(path) = args.get(1) else {
        eprintln!("usage: a2-ephyra vfscase <case.json> [--mutate]");
        return 2;
    };
    let text = match std::fs::read_to_string(path) {
        Ok(t) => t,
        Err(e) => {
            eprintln!("read {path}: {e}");
            return 2;
        }
    };
    let case: VfsCase = match serde_json::from_str(&text) {
        Ok(c) => c,
        Err(e) => {
            eprintln!("parse {path}: {e}");
            return 2;
        }
    };
    let mutate = args.iter().any(|a| a == "--mutate");
    let one = |case: &VfsCase| match run_vfs(case, mutate) {
        Ok(res) => {
            let mut v = serde_json::to_value(&res).expect("vfs result serializes");
            v["case"] = serde_json::to_value(case).expect("vfs case serializes");
            v["mutated"] = serde_json::Value::Bool(mutate);
            v["artifacts"] = serde_json::to_value(a2_ephyra_adapter::vfs::vfs_artifact_map())
                .expect("artifact map serializes");
            println!("{v}");
            Some(res)
        }
        Err(e) => {
            eprintln!("driver error: {e}");
            None
        }
    };
    match one(&case) {
        None => 1,
        Some(first) if !replay => {
            if first.passed { 0 } else { 1 }
        }
        Some(first) => match one(&case) {
            Some(second)
                if second.passed == first.passed
                    && second.failure_signature == first.failure_signature
                    && second.op_rcs == first.op_rcs
                    && second.tree_hash == first.tree_hash =>
            {
                0
            }
            _ => {
                eprintln!("vfs replay divergence");
                1
            }
        },
    }
}

fn cmd_net(args: &[String], replay: bool) -> i32 {
    let Some(path) = args.get(1) else {
        eprintln!("usage: a2-ephyra netcase <case.json> [--mutate]");
        return 2;
    };
    let text = match std::fs::read_to_string(path) {
        Ok(t) => t,
        Err(e) => {
            eprintln!("read {path}: {e}");
            return 2;
        }
    };
    let case: NetCase = match serde_json::from_str(&text) {
        Ok(c) => c,
        Err(e) => {
            eprintln!("parse {path}: {e}");
            return 2;
        }
    };
    let mutate = args.iter().any(|a| a == "--mutate");
    let one = |case: &NetCase| match run_net(case, mutate) {
        Ok(res) => {
            let mut v = serde_json::to_value(&res).expect("net result serializes");
            v["case"] = serde_json::to_value(case).expect("net case serializes");
            v["mutated"] = serde_json::Value::Bool(mutate);
            v["artifacts"] = serde_json::to_value(a2_ephyra_adapter::net::net_artifact_map())
                .expect("artifact map serializes");
            println!("{v}");
            Some(res)
        }
        Err(e) => {
            eprintln!("driver error: {e}");
            None
        }
    };
    match one(&case) {
        None => 1,
        Some(first) if !replay => {
            if first.passed { 0 } else { 1 }
        }
        Some(first) => match one(&case) {
            Some(second)
                if second.passed == first.passed
                    && second.failure_signature == first.failure_signature
                    && second.wire_len == first.wire_len
                    && second.frames == first.frames
                    && second.crc_errors == first.crc_errors
                    && second.oversize == first.oversize
                    && second.resyncs == first.resyncs =>
            {
                0
            }
            _ => {
                eprintln!("net replay divergence");
                1
            }
        },
    }
}

fn cmd_perf(args: &[String], replay: bool) -> i32 {
    let Some(path) = args.get(1) else {
        eprintln!("usage: a2-ephyra percase <case.json> [--mutate]  (JSON: PerfCase wrapping a CopyCase)");
        return 2;
    };
    let text = match std::fs::read_to_string(path) {
        Ok(t) => t,
        Err(e) => {
            eprintln!("read {path}: {e}");
            return 2;
        }
    };
    let case: PerfCase = match serde_json::from_str(&text) {
        Ok(c) => c,
        Err(e) => {
            eprintln!("parse {path}: {e}");
            return 2;
        }
    };
    let mutate = args.iter().any(|a| a == "--mutate");
    let one = |case: &PerfCase| match run_perf(case, mutate) {
        Ok(res) => {
            let mut v = serde_json::to_value(&res).expect("perf result serializes");
            v["case"] = serde_json::to_value(case).expect("perf case serializes");
            v["mutated"] = serde_json::Value::Bool(mutate);
            v["artifacts"] = serde_json::to_value(a2_ephyra_adapter::perf::perf_artifact_map())
                .expect("artifact map serializes");
            println!("{v}");
            Some(res)
        }
        Err(e) => {
            eprintln!("driver error: {e}");
            None
        }
    };
    match one(&case) {
        None => 1,
        Some(first) if !replay => {
            if first.passed { 0 } else { 1 }
        }
        Some(first) => match one(&case) {
            Some(second)
                if second.passed == first.passed
                    && second.failure_signature == first.failure_signature
                    && second.cycles == first.cycles
                    && second.bound == first.bound =>
            {
                0
            }
            _ => {
                eprintln!("perf replay divergence");
                1
            }
        },
    }
}

fn cmd_tiny(args: &[String], replay: bool) -> i32 {
    let Some(path) = args.get(1) else {
        eprintln!("usage: a2-ephyra tinycase <case.json> [--mutate]");
        return 2;
    };
    let text = match std::fs::read_to_string(path) {
        Ok(t) => t,
        Err(e) => {
            eprintln!("read {path}: {e}");
            return 2;
        }
    };
    let case: TinyCase = match serde_json::from_str(&text) {
        Ok(c) => c,
        Err(e) => {
            eprintln!("parse {path}: {e}");
            return 2;
        }
    };
    let mutate = args.iter().any(|a| a == "--mutate");
    let one = |case: &TinyCase| match run_tiny(case, mutate) {
        Ok(res) => {
            let mut v = serde_json::to_value(&res).expect("tiny result serializes");
            v["case"] = serde_json::to_value(case).expect("tiny case serializes");
            v["mutated"] = serde_json::Value::Bool(mutate);
            v["artifacts"] = serde_json::to_value(a2_ephyra_adapter::diff::tiny_artifact_map())
                .expect("artifact map serializes");
            println!("{v}");
            Some(res)
        }
        Err(e) => {
            eprintln!("driver error: {e}");
            None
        }
    };
    match one(&case) {
        None => 1,
        Some(first) if !replay => {
            if first.passed { 0 } else { 1 }
        }
        Some(first) => match one(&case) {
            Some(second)
                if second.passed == first.passed
                    && second.failure_signature == first.failure_signature
                    && second.out_llvm == first.out_llvm
                    && second.out_cc65 == first.out_cc65
                    && second.expected == first.expected =>
            {
                0
            }
            _ => {
                eprintln!("tiny replay divergence");
                1
            }
        },
    }
}

fn cmd_b1c(args: &[String], replay: bool) -> i32 {
    let Some(path) = args.get(1) else {
        eprintln!("usage: a2-ephyra b1ccase <case.json> [--mutate]");
        return 2;
    };
    let text = match std::fs::read_to_string(path) {
        Ok(t) => t,
        Err(e) => {
            eprintln!("read {path}: {e}");
            return 2;
        }
    };
    let case: B1cCase = match serde_json::from_str(&text) {
        Ok(c) => c,
        Err(e) => {
            eprintln!("parse {path}: {e}");
            return 2;
        }
    };
    let mutate = args.iter().any(|a| a == "--mutate");
    let one = |case: &B1cCase| match run_b1c(case, mutate) {
        Ok(res) => {
            let mut v = serde_json::to_value(&res).expect("b1c result serializes");
            v["case"] = serde_json::to_value(case).expect("b1c case serializes");
            v["mutated"] = serde_json::Value::Bool(mutate);
            v["artifacts"] = serde_json::to_value(b1c_artifact_map()).expect("artifact map serializes");
            println!("{v}");
            Some(res)
        }
        Err(e) => {
            eprintln!("driver error: {e}");
            None
        }
    };
    match one(&case) {
        None => 1,
        Some(first) if !replay => {
            if first.passed {
                0
            } else {
                1
            }
        }
        Some(first) => match one(&case) {
            Some(second)
                if second.passed == first.passed
                    && second.failure_signature == first.failure_signature
                    && second.cycles == first.cycles
                    && second.res == first.res
                    && second.annex == first.annex
                    && second.pstat_buf == first.pstat_buf =>
            {
                0
            }
            _ => {
                eprintln!("b1c replay divergence");
                1
            }
        },
    }
}

fn cmd_kstat(args: &[String], replay: bool) -> i32 {
    let Some(path) = args.get(1) else {
        eprintln!("usage: a2-ephyra kcase <case.json> [--mutate]");
        return 2;
    };
    let text = match std::fs::read_to_string(path) {
        Ok(t) => t,
        Err(e) => {
            eprintln!("read {path}: {e}");
            return 2;
        }
    };
    let case: KstatCase = match serde_json::from_str(&text) {
        Ok(c) => c,
        Err(e) => {
            eprintln!("parse {path}: {e}");
            return 2;
        }
    };
    let mutate = args.iter().any(|a| a == "--mutate");
    let one = |case: &KstatCase| match run_kstat(case, mutate) {
        Ok(res) => {
            let mut v = serde_json::to_value(&res).expect("kstat result serializes");
            v["case"] = serde_json::to_value(case).expect("kstat case serializes");
            v["mutated"] = serde_json::Value::Bool(mutate);
            v["artifacts"] = serde_json::to_value(kstat_artifact_map()).expect("artifact map serializes");
            println!("{v}");
            Some(res)
        }
        Err(e) => {
            eprintln!("driver error: {e}");
            None
        }
    };
    match one(&case) {
        None => 1,
        Some(first) if !replay => {
            if first.passed {
                0
            } else {
                1
            }
        }
        Some(first) => match one(&case) {
            Some(second)
                if second.passed == first.passed
                    && second.failure_signature == first.failure_signature
                    && second.cycles == first.cycles
                    && second.mask == first.mask
                    && second.op1 == first.op1 =>
            {
                0
            }
            _ => {
                eprintln!("kstat replay divergence");
                1
            }
        },
    }
}

fn cmd_ssc(args: &[String], replay: bool) -> i32 {
    let Some(path) = args.get(1) else {
        eprintln!("usage: a2-ephyra ssccase <case.json> [--mutate]");
        return 2;
    };
    let text = match std::fs::read_to_string(path) {
        Ok(t) => t,
        Err(e) => {
            eprintln!("read {path}: {e}");
            return 2;
        }
    };
    let case: SscCase = match serde_json::from_str(&text) {
        Ok(c) => c,
        Err(e) => {
            eprintln!("parse {path}: {e}");
            return 2;
        }
    };
    let mutate = args.iter().any(|a| a == "--mutate");
    let one = |case: &SscCase| match run_ssc(case, mutate) {
        Ok(res) => {
            let mut v = serde_json::to_value(&res).expect("ssc result serializes");
            v["case"] = serde_json::to_value(case).expect("ssc case serializes");
            v["mutated"] = serde_json::Value::Bool(mutate);
            println!("{v}");
            Some(res)
        }
        Err(e) => {
            eprintln!("driver error: {e}");
            None
        }
    };
    match one(&case) {
        None => 1,
        Some(first) if !replay => {
            if first.passed {
                0
            } else {
                1
            }
        }
        Some(first) => match one(&case) {
            Some(second)
                if second.passed == first.passed
                    && second.failure_signature == first.failure_signature
                    && second.trace_hash == first.trace_hash =>
            {
                0
            }
            _ => {
                eprintln!("ssc replay divergence");
                1
            }
        },
    }
}

fn cmd_ramworks(args: &[String], replay: bool) -> i32 {
    let Some(path) = args.get(1) else {
        eprintln!("usage: a2-ephyra rwcase <case.json> [--mutate]");
        return 2;
    };
    let text = match std::fs::read_to_string(path) {
        Ok(t) => t,
        Err(e) => {
            eprintln!("read {path}: {e}");
            return 2;
        }
    };
    let case: RamworksCase = match serde_json::from_str(&text) {
        Ok(c) => c,
        Err(e) => {
            eprintln!("parse {path}: {e}");
            return 2;
        }
    };
    let mutate = args.iter().any(|a| a == "--mutate");
    let one = |case: &RamworksCase| match run_ramworks(case, mutate) {
        Ok(res) => {
            let mut v = serde_json::to_value(&res).expect("ramworks result serializes");
            v["case"] = serde_json::to_value(case).expect("ramworks case serializes");
            v["mutated"] = serde_json::Value::Bool(mutate);
            println!("{v}");
            Some(res)
        }
        Err(e) => {
            eprintln!("driver error: {e}");
            None
        }
    };
    match one(&case) {
        None => 1,
        Some(first) if !replay => {
            if first.passed {
                0
            } else {
                1
            }
        }
        Some(first) => match one(&case) {
            Some(second)
                if second.passed == first.passed
                    && second.failure_signature == first.failure_signature
                    && second.vfs == first.vfs
                    && second.tmpfs == first.tmpfs
                    && second.free_len == first.free_len =>
            {
                0
            }
            _ => {
                eprintln!("ramworks replay divergence");
                1
            }
        },
    }
}

fn cmd_runlevel(args: &[String], replay: bool) -> i32 {
    let Some(path) = args.get(1) else {
        eprintln!("usage: a2-ephyra rcase <case.json> [--mutate]");
        return 2;
    };
    let text = match std::fs::read_to_string(path) {
        Ok(t) => t,
        Err(e) => {
            eprintln!("read {path}: {e}");
            return 2;
        }
    };
    let case: RunlevelCase = match serde_json::from_str(&text) {
        Ok(c) => c,
        Err(e) => {
            eprintln!("parse {path}: {e}");
            return 2;
        }
    };
    let mutate = args.iter().any(|a| a == "--mutate");
    let one = |case: &RunlevelCase| match run_runlevel(case, mutate) {
        Ok(res) => {
            let mut v = serde_json::to_value(&res).expect("runlevel result serializes");
            v["case"] = serde_json::to_value(case).expect("runlevel case serializes");
            v["mutated"] = serde_json::Value::Bool(mutate);
            println!("{v}");
            Some(res)
        }
        Err(e) => {
            eprintln!("driver error: {e}");
            None
        }
    };
    match one(&case) {
        None => 1,
        Some(first) if !replay => {
            if first.passed {
                0
            } else {
                1
            }
        }
        Some(first) => match one(&case) {
            Some(second)
                if second.passed == first.passed
                    && second.failure_signature == first.failure_signature
                    && second.level == first.level
                    && second.enables == first.enables =>
            {
                0
            }
            _ => {
                eprintln!("runlevel replay divergence");
                1
            }
        },
    }
}

fn cmd_kstat_mask(args: &[String], replay: bool) -> i32 {
    let Some(path) = args.get(1) else {
        eprintln!("usage: a2-ephyra kmcase <case.json> [--mutate]");
        return 2;
    };
    let text = match std::fs::read_to_string(path) {
        Ok(t) => t,
        Err(e) => {
            eprintln!("read {path}: {e}");
            return 2;
        }
    };
    let case: KstatMaskCase = match serde_json::from_str(&text) {
        Ok(c) => c,
        Err(e) => {
            eprintln!("parse {path}: {e}");
            return 2;
        }
    };
    let mutate = args.iter().any(|a| a == "--mutate");
    let one = |case: &KstatMaskCase| match run_kstat_mask(case, mutate) {
        Ok(res) => {
            let mut v = serde_json::to_value(&res).expect("kstat_mask result serializes");
            v["case"] = serde_json::to_value(case).expect("kstat_mask case serializes");
            v["mutated"] = serde_json::Value::Bool(mutate);
            println!("{v}");
            Some(res)
        }
        Err(e) => {
            eprintln!("model error: {e}");
            None
        }
    };
    match one(&case) {
        None => 1,
        Some(first) if !replay => {
            if first.passed {
                0
            } else {
                1
            }
        }
        Some(first) => match one(&case) {
            Some(second)
                if serde_json::to_value(&second).ok() == serde_json::to_value(&first).ok() =>
            {
                0
            }
            _ => {
                eprintln!("kstat_mask replay divergence");
                1
            }
        },
    }
}

fn cmd_doas(args: &[String], replay: bool) -> i32 {
    let Some(path) = args.get(1) else {
        eprintln!("usage: a2-ephyra doascase <case.json> [--mutate]");
        return 2;
    };
    let text = match std::fs::read_to_string(path) {
        Ok(t) => t,
        Err(e) => {
            eprintln!("read {path}: {e}");
            return 2;
        }
    };
    let case: DoasCase = match serde_json::from_str(&text) {
        Ok(c) => c,
        Err(e) => {
            eprintln!("parse {path}: {e}");
            return 2;
        }
    };
    let mutate = args.iter().any(|a| a == "--mutate");
    let one = |case: &DoasCase| match run_doas(case, mutate) {
        Ok(res) => {
            let mut v = serde_json::to_value(&res).expect("doas result serializes");
            v["case"] = serde_json::to_value(case).expect("doas case serializes");
            v["mutated"] = serde_json::Value::Bool(mutate);
            println!("{v}");
            Some(res)
        }
        Err(e) => {
            eprintln!("driver error: {e}");
            None
        }
    };
    match one(&case) {
        None => 1,
        Some(first) if !replay => {
            if first.passed {
                0
            } else {
                1
            }
        }
        Some(first) => match one(&case) {
            Some(second)
                if serde_json::to_value(&second).ok() == serde_json::to_value(&first).ok() =>
            {
                0
            }
            _ => {
                eprintln!("doas replay divergence");
                1
            }
        },
    }
}

fn cmd_zx02(args: &[String], replay: bool) -> i32 {
    let Some(path) = args.get(1) else {
        eprintln!("usage: a2-ephyra zxcase <case.json> [--mutate]");
        return 2;
    };
    let text = match std::fs::read_to_string(path) {
        Ok(t) => t,
        Err(e) => {
            eprintln!("read {path}: {e}");
            return 2;
        }
    };
    let case: Zx02Plan = match serde_json::from_str(&text) {
        Ok(c) => c,
        Err(e) => {
            eprintln!("parse {path}: {e}");
            return 2;
        }
    };
    let mutate = args.iter().any(|a| a == "--mutate");
    let one = |case: &Zx02Plan| match run_zx02(case, mutate) {
        Ok(res) => {
            let mut v = serde_json::to_value(&res).expect("zx02 result serializes");
            v["case"] = serde_json::to_value(case).expect("zx02 case serializes");
            v["mutated"] = serde_json::Value::Bool(mutate);
            println!("{v}");
            Some(res)
        }
        Err(e) => {
            eprintln!("driver error: {e}");
            None
        }
    };
    match one(&case) {
        None => 1,
        Some(first) if !replay => {
            if first.passed {
                0
            } else {
                1
            }
        }
        Some(first) => match one(&case) {
            Some(second)
                if serde_json::to_value(&second).ok() == serde_json::to_value(&first).ok() =>
            {
                0
            }
            _ => {
                eprintln!("zx02 replay divergence");
                1
            }
        },
    }
}

fn cmd_pkg(args: &[String], replay: bool) -> i32 {
    let Some(path) = args.get(1) else {
        eprintln!("usage: a2-ephyra pkcase <case.json> [--mutate]");
        return 2;
    };
    let text = match std::fs::read_to_string(path) {
        Ok(t) => t,
        Err(e) => {
            eprintln!("read {path}: {e}");
            return 2;
        }
    };
    let case: PkgCase = match serde_json::from_str(&text) {
        Ok(c) => c,
        Err(e) => {
            eprintln!("parse {path}: {e}");
            return 2;
        }
    };
    let mutate = args.iter().any(|a| a == "--mutate");
    let one = |case: &PkgCase| match run_pkg(case, mutate) {
        Ok(res) => {
            let mut v = serde_json::to_value(&res).expect("pkg result serializes");
            v["case"] = serde_json::to_value(case).expect("pkg case serializes");
            v["mutated"] = serde_json::Value::Bool(mutate);
            println!("{v}");
            Some(res)
        }
        Err(e) => {
            eprintln!("driver error: {e}");
            None
        }
    };
    match one(&case) {
        None => 1,
        Some(first) if !replay => {
            if first.passed {
                0
            } else {
                1
            }
        }
        Some(first) => match one(&case) {
            Some(second)
                if serde_json::to_value(&second).ok() == serde_json::to_value(&first).ok() =>
            {
                0
            }
            _ => {
                eprintln!("pkg replay divergence");
                1
            }
        },
    }
}

fn cmd_campaign(args: &[String]) -> i32 {
    if args.iter().skip(1).any(|a| a == "--help" || a == "-h") {
        print!("{CAMPAIGN_USAGE}");
        return 0;
    }
    if let Err(e) = validate_campaign_args(&args[1..]) {
        eprintln!("{e}\n{CAMPAIGN_USAGE}");
        return 2;
    }
    let smoke = args.iter().any(|a| a == "--smoke");
    let cases: u64 = if smoke {
        10
    } else {
        arg(args, "--cases").and_then(|v| v.parse().ok()).unwrap_or(150)
    };
    let seeds: Vec<u64> = match arg(args, "--seeds") {
        Some(list) => list
            .split(',')
            .filter_map(|s| {
                let s = s.trim();
                u64::from_str_radix(s.strip_prefix("0x").unwrap_or(s), 16)
                    .ok()
                    .or_else(|| s.parse().ok())
            })
            .collect(),
        None => vec![0xA21100, 0xA21101],
    };
    if seeds.len() < 2 {
        eprintln!("campaign requires >=2 seeds (got {:?})", seeds);
        return 2;
    }
    let force = arg(args, "--force-failure");
    let ticket = if let Some(p) = arg(args, "--failure-ticket") {
        Some(TicketTarget::File(std::path::PathBuf::from(p)))
    } else {
        arg(args, "--failure-ticket-dir").map(|d| TicketTarget::Dir(std::path::PathBuf::from(d)))
    };
    let manifest = a2_ephyra_adapter::campaign::run_campaign_with_force(
        &seeds,
        cases,
        force.as_deref(),
    );
    if let Some(target) = &ticket {
        match emit_failure_tickets(&manifest, target) {
            Ok(paths) => {
                for p in &paths {
                    println!("failure-ticket {}", p.display());
                }
                if paths.is_empty() {
                    eprintln!("failure-ticket: no failures, 0 tickets written");
                }
            }
            Err(e) => {
                eprintln!("failure-ticket: {e}");
                return 1;
            }
        }
    }
    let out_path = match arg(args, "--out") {
        Some(p) => std::path::PathBuf::from(p),
        None => a2_ephyra_adapter::tmp::track_path(std::env::temp_dir()
            .join(format!("a2ephyra-campaign-{}", std::process::id())))
            .join("campaign-manifest.json"),
    };
    if let Some(parent) = out_path.parent() {
        if let Err(e) = std::fs::create_dir_all(parent) {
            eprintln!("create {}: {e}", parent.display());
            return 1;
        }
    }
    match serde_json::to_string_pretty(&manifest) {
        Ok(text) => match std::fs::write(&out_path, text) {
            Ok(()) => {
                println!("{}", out_path.display());
                let failed: usize = manifest.slices.iter().map(|s| s.failed).sum();
                if failed == 0 { 0 } else { 1 }
            }
            Err(e) => {
                eprintln!("write {}: {e}", out_path.display());
                1
            }
        },
        Err(e) => {
            eprintln!("serialize manifest: {e}");
            1
        }
    }
}

/// A2-1135: equal-budget generator comparison, printed as JSON.
fn cmd_guestcov(args: &[String]) -> i32 {
    let slice = arg(args, "--slice").unwrap_or_else(|| "copy".into());
    let cases = arg(args, "--cases")
        .and_then(|s| s.parse::<u64>().ok())
        .unwrap_or(24);
    match a2_ephyra_adapter::campaign::guest_comparison(&slice, cases) {
        Ok(cmp) => match serde_json::to_string_pretty(&cmp) {
            Ok(text) => {
                match arg(args, "--out") {
                    Some(p) => {
                        let path = std::path::PathBuf::from(p);
                        if let Some(parent) = path.parent() {
                            let _ = std::fs::create_dir_all(parent);
                        }
                        if let Err(e) = std::fs::write(&path, &text) {
                            eprintln!("write {}: {e}", path.display());
                            return 1;
                        }
                        println!("{}", path.display());
                    }
                    None => println!("{text}"),
                }
                let ok = cmp.classes_delta >= 0 && cmp.pcs_delta >= 0;
                if !ok {
                    eprintln!(
                        "guestcov: edge generator did not dominate (pcs {:+}, classes {:+})",
                        cmp.pcs_delta, cmp.classes_delta
                    );
                }
                0
            }
            Err(e) => {
                eprintln!("serialize guestcov: {e}");
                1
            }
        },
        Err(e) => {
            eprintln!("guestcov: {e}");
            1
        }
    }
}

/// A2-1137 #10: one scheduler/pipe case (or two identical replays).
fn cmd_sched(args: &[String], replay: bool) -> i32 {
    let Some(path) = args.get(1) else {
        eprintln!("usage: a2-ephyra schedcase <case.json> [--mutate]");
        return 2;
    };
    let text = match std::fs::read_to_string(path) {
        Ok(t) => t,
        Err(e) => {
            eprintln!("read {path}: {e}");
            return 2;
        }
    };
    let case: SchedCase = match serde_json::from_str(&text) {
        Ok(c) => c,
        Err(e) => {
            eprintln!("parse {path}: {e}");
            return 2;
        }
    };
    let mutate = args.iter().any(|a| a == "--mutate");
    let one = |case: &SchedCase| match run_sched(case, mutate) {
        Ok(res) => {
            let mut v = serde_json::to_value(&res).expect("sched result serializes");
            v["case"] = serde_json::to_value(case).expect("sched case serializes");
            v["mutated"] = serde_json::Value::Bool(mutate);
            println!("{v}");
            Some(res)
        }
        Err(e) => {
            eprintln!("driver error: {e}");
            None
        }
    };
    match one(&case) {
        None => 1,
        Some(first) if !replay => {
            if first.passed {
                0
            } else {
                1
            }
        }
        Some(first) => match one(&case) {
            Some(second) if serde_json::to_value(&second).ok() == serde_json::to_value(&first).ok() => {
                if first.passed { 0 } else { 1 }
            }
            _ => 1,
        },
    }
}

/// A2-1137 #6: one typed-C AST case (or two identical replays).
fn cmd_comp(args: &[String], replay: bool) -> i32 {
    let Some(path) = args.get(1) else {
        eprintln!("usage: a2-ephyra compcase <case.json> [--mutate]");
        return 2;
    };
    let text = match std::fs::read_to_string(path) {
        Ok(t) => t,
        Err(e) => { eprintln!("read {path}: {e}"); return 2; }
    };
    let case: CompCase = match serde_json::from_str(&text) {
        Ok(c) => c,
        Err(e) => { eprintln!("parse {path}: {e}"); return 2; }
    };
    let mutate = args.iter().any(|a| a == "--mutate");
    let one = |case: &CompCase| match run_comp(case, mutate) {
        Ok(res) => {
            let mut v = serde_json::to_value(&res).expect("comp result serializes");
            v["case"] = serde_json::to_value(case).expect("comp case serializes");
            v["mutated"] = serde_json::Value::Bool(mutate);
            println!("{v}");
            Some(res)
        }
        Err(e) => { eprintln!("driver error: {e}"); None }
    };
    match one(&case) {
        None => 1,
        Some(first) if !replay => if first.passed { 0 } else { 1 },
        Some(first) => match one(&case) {
            Some(second) if serde_json::to_value(&second).ok() == serde_json::to_value(&first).ok() => {
                if first.passed { 0 } else { 1 }
            }
            _ => 1,
        },
    }
}

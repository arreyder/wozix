//! ROCK Slice 146 `drive4_master_fold_contract` (A2-1697): pin the
//! DRIVE4 master-fold tree at `2ebd6c96` (inetd relisten +
//! child_terminate, W5100 IPRAW, mshwrap ci_poll_ms chunking, msh
//! fork rc=126, PRC_NICE clamp grammar, rc.conf/utmp/watch tokens).
//! Per-key observables throughout; mutants anchor on pinned lines and
//! must die by model-line mismatches, never struct pins/build errors.
use crate::case::{D4fCase, D4fInput};
use serde::{Deserialize, Serialize};
use std::path::{Path, PathBuf};
use std::sync::OnceLock;
#[cfg(test)]
use std::collections::BTreeSet;

pub const D4F_REV: &str = "2ebd6c96863b80a08eda146a93ad61c2f738da87";
pub const D4F_INETD_SHA: &str = "3410f855ac199bcc602a4cec95ec02585d99e952bf2e1395eed3e863fe02e582";
pub const D4F_W5100_SHA: &str = "dc43978804b93928ac8e1e974e0c48ba78565994ebc62b6204b685b667a7cbb7";
pub const D4F_MSHWRAP_SHA: &str = "249a70ef2b8a1cf1c08157efc66422fbbf41d26f8c2718ec185779eac996a0ab";
pub const D4F_CRTIDLE_SHA: &str = "e1b86d58b16af4357671f655f6495d4b508616db0fc140a3d1da69b090c0e385";
pub const D4F_BANK1NICE_SHA: &str = "8785c4382412c763c9657e2690f6e9c929d6f0747127d5db0933cba8eb2044fd";
pub const D4F_NICECORE_SHA: &str = "92105d20971861221e540a09b781d9696966b43a0cf416f1062a5bc23cfe12c2";
pub const D4F_RCCONF_SHA: &str = "e0547e6a755935b31f71f4332bd3080a1175e4768622f996d358d1bdd62d2579";
pub const D4F_WATCH_SHA: &str = "381c52b2ee6e63a694d61b69a31900c28ece064240dc84f3d04247d22fe4594a";
pub const D4F_UTMP_SHA: &str = "b978778188c3aa6cb0546f0973d27e96cf7a9f743238f692a6dbb9edc9d07036";
pub const D4F_WKS_SHA: &str = "c583bc9e3253c8ffd2de00c4de2e4ff37b6224b79bd78a1b3172478d694df378";
pub const D4F_MSH_SHA: &str = "48b19231f80a41dd9162ef0d34f09fa02aefee05da478fe30707b3471ac2605d";

const REL_INETD: &str = "apps/maux/inetd.c";
const REL_W5100: &str = "os/maux/direct/drv/w5100.s";
const REL_MSHWRAP: &str = "apps/maux/mshwrap.c";
const REL_CRTIDLE: &str = "apps/maux/crtidle_core.h";
const REL_BANK1NICE: &str = "os/maux/direct/bank1_nice.inc";
const REL_NICECORE: &str = "apps/maux/nice_core.h";
const REL_RCCONF: &str = "etc/rc.conf";
const REL_WATCH: &str = "apps/maux/watch_core.h";
const REL_UTMP: &str = "apps/maux/utmp.h";
const REL_WKS: &str = "scripts/check-direct-workstation.py";
const REL_MSH: &str = "apps/maux/msh.c";

fn d4f_files() -> Vec<crate::pin_tree::PinFile<'static>> {
    use crate::pin_tree::PinFile;
    vec![
        PinFile { rel: REL_INETD, sha: D4F_INETD_SHA }, PinFile { rel: REL_W5100, sha: D4F_W5100_SHA },
        PinFile { rel: REL_MSHWRAP, sha: D4F_MSHWRAP_SHA }, PinFile { rel: REL_CRTIDLE, sha: D4F_CRTIDLE_SHA },
        PinFile { rel: REL_BANK1NICE, sha: D4F_BANK1NICE_SHA }, PinFile { rel: REL_NICECORE, sha: D4F_NICECORE_SHA },
        PinFile { rel: REL_RCCONF, sha: D4F_RCCONF_SHA }, PinFile { rel: REL_WATCH, sha: D4F_WATCH_SHA },
        PinFile { rel: REL_UTMP, sha: D4F_UTMP_SHA }, PinFile { rel: REL_WKS, sha: D4F_WKS_SHA },
        PinFile { rel: REL_MSH, sha: D4F_MSH_SHA },
    ]
}
fn d4f_candidates() -> Vec<PathBuf> {
    let mut cands = Vec::new();
    if let Ok(p) = std::env::var("A2_D4F_TREE") { cands.push(PathBuf::from(p)); }
    let root = crate::driver::root();
    if let Some(parent) = root.parent() { cands.push(parent.join("a2-1643")); }
    cands.push(root);
    cands
}
pub fn d4f_tree() -> Result<PathBuf, String> { crate::pin_tree::resolve_pinned_tree(&d4f_candidates(), D4F_REV, &d4f_files()) }

#[derive(Clone, Copy)]
pub struct D4fFlags {
    pub relisten16: bool, pub grace2: bool, pub reap30: bool,
    pub ipraw_hdr6: bool, pub udp_hdr8: bool, pub sock_mask: bool,
    pub poll_max: bool, pub poll_disable: bool, pub poll_cap: bool,
    pub fork126: bool, pub notfound127: bool, pub nice_clamp_lo: bool,
    pub nice_clamp_hi: bool, pub nice_limit: bool, pub nice_default10: bool,
    pub login_no: bool, pub utmp_path0: bool, pub watch_max: bool,
    pub wks_ni: bool,
}
impl D4fFlags {
    pub fn clean() -> Self { Self {
        relisten16: true, grace2: true, reap30: true,
        ipraw_hdr6: true, udp_hdr8: true, sock_mask: true,
        poll_max: true, poll_disable: true, poll_cap: true,
        fork126: true, notfound127: true, nice_clamp_lo: true,
        nice_clamp_hi: true, nice_limit: true, nice_default10: true,
        login_no: true, utmp_path0: true, watch_max: true,
        wks_ni: true,
    } }
}

fn expected_line(i: &D4fInput) -> String { model_line(&D4fFlags::clean(), i) }

fn model_line(f: &D4fFlags, i: &D4fInput) -> String {
    match i.kind {
        0 => {
            // relisten: bounded retry, tries needed = p0+1 (1..9 mapped
            // to tries 1,2,4,8,16,17,20,32,33 via table offsets).
            let tries_needed = [1u32, 2, 4, 8, 16, 17, 20, 32, 33][i.p0 as usize];
            let bound = if f.relisten16 { 16 } else { 1 };
            let ok = tries_needed <= bound;
            format!("k0 tries_needed={tries_needed} bound={bound} out={} listens={}", if ok { "id" } else { "fail" }, if ok { tries_needed } else { bound })
        }
        1 => {
            // child_terminate escalation per scen.
            let grace = if f.grace2 { 2 } else { 30 };
            let reap = if f.reap30 { 30 } else { 2 };
            let (sig, tick): (&str, u32) = match i.p0 {
                0 => ("none", 0),
                1 => ("TERM", grace),
                2 => ("KILL", reap),
                _ => ("reaped-err", 0),
            };
            format!("k1 scen={} grace={grace} reap={reap} first_signal={sig} at_tick={tick}", i.p0)
        }
        2 => {
            // W5100 datagram RX header lengths: UDP 8, IPRAW 6, TCP/other 0.
            let (proto, hdr): (&str, u32) = match i.p0 {
                0 => ("UDP", if f.udp_hdr8 { 8 } else { 6 }),
                1 => ("IPRAW", if f.ipraw_hdr6 { 6 } else { 8 }),
                2 => ("TCP", 0),
                _ => ("OTHER", 0),
            };
            format!("k2 scen={} proto={proto} hdrlen={hdr} sockmask2={}", i.p0, f.sock_mask as u8)
        }
        3 => {
            // ci_poll_ms: timeout_s scen (0 disabled, 1 s, 30 s, 300 s,
            // expired, 2 s) with idle elapsed from p1.
            let timeout_s = [0u64, 1, 30, 300, 10, 2][i.p0 as usize];
            let max_ms: u32 = if f.poll_max { 30000 } else { 3000 };
            if timeout_s == 0 && f.poll_disable {
                format!("k3 timeout=0 ms=-1")
            } else if i.p0 == 4 {
                format!("k3 timeout={timeout_s} ms=0 expired=1")
            } else {
                let left_ms = (timeout_s * 1000) as u32;
                let ms = left_ms.min(max_ms);
                let capped = if f.poll_cap { ms } else { left_ms.min(32767) };
                format!("k3 timeout={timeout_s} ms={capped} capped={}", (left_ms > max_ms) as u8)
            }
        }
        4 => {
            // BI_EXEC fork/exec rc mapping.
            let (out, rc): (&str, i32) = match i.p0 {
                0 => ("exec-fail", if f.fork126 { 126 } else { 1 }),
                1 => ("notfound", if f.notfound127 { 127 } else { 126 }),
                2 => ("exec-ok", 0),
                _ => ("noarg", 0),
            };
            format!("k4 scen={} out={out} rc={rc}", i.p0)
        }
        5 => {
            // nice_num parse bound + clamp: input values table.
            let raw = [-50i32, -41, -20, -1, 0, 19, 40, 99][i.p0 as usize];
            let limit = if f.nice_limit { 40 } else { 99 };
            let parsed = raw.clamp(-limit, limit);
            let lo = if f.nice_clamp_lo { -20 } else { -99 };
            let hi = if f.nice_clamp_hi { 19 } else { 99 };
            format!("k5 raw={raw} parsed={parsed} clamped={}", parsed.clamp(lo, hi))
        }
        _ => {
            let tok = match i.p0 {
                0 => if f.login_no { "login-no" } else { "login-missing" },
                1 => if f.utmp_path0 { "utmp-path0" } else { "utmp-missing" },
                2 => if f.watch_max { "watch-max3600" } else { "watch-maxX" },
                3 => if f.nice_default10 { "nice-def10" } else { "nice-defX" },
                4 => if f.wks_ni { "ps-ni-col" } else { "ps-no-ni" },
                _ => if f.fork126 { "fork126" } else { "forkX" },
            };
            format!("k6 scen={} tok={tok}", i.p0)
        }
    }
}

#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub enum D4fMut {
    Clean, Relisten16, Grace2, Reap30, IprawHdr6, UdpHdr8, SockMask,
    PollMax, PollDisable, PollCap, Fork126, Notfound127, NiceClampLo,
    NiceClampHi, NiceLimit, NiceDefault10, LoginNo, UtmpPath0, WatchMax, WksNi,
}
pub const D4F_MUTATIONS: [D4fMut; 19] = [
    D4fMut::Relisten16, D4fMut::Grace2, D4fMut::Reap30, D4fMut::IprawHdr6,
    D4fMut::UdpHdr8, D4fMut::SockMask, D4fMut::PollMax, D4fMut::PollDisable,
    D4fMut::PollCap, D4fMut::Fork126, D4fMut::Notfound127, D4fMut::NiceClampLo,
    D4fMut::NiceClampHi, D4fMut::NiceLimit, D4fMut::NiceDefault10,
    D4fMut::LoginNo, D4fMut::UtmpPath0, D4fMut::WatchMax, D4fMut::WksNi,
];
impl D4fMut {
    pub fn tag(&self) -> &'static str {
        match self {
            D4fMut::Clean => "clean", D4fMut::Relisten16 => "relisten16",
            D4fMut::Grace2 => "grace2", D4fMut::Reap30 => "reap30",
            D4fMut::IprawHdr6 => "ipraw-hdr6", D4fMut::UdpHdr8 => "udp-hdr8",
            D4fMut::SockMask => "sock-mask", D4fMut::PollMax => "poll-max",
            D4fMut::PollDisable => "poll-disable", D4fMut::PollCap => "poll-cap",
            D4fMut::Fork126 => "fork126", D4fMut::Notfound127 => "notfound127",
            D4fMut::NiceClampLo => "nice-clamp-lo", D4fMut::NiceClampHi => "nice-clamp-hi",
            D4fMut::NiceLimit => "nice-limit", D4fMut::NiceDefault10 => "nice-def10",
            D4fMut::LoginNo => "login-no", D4fMut::UtmpPath0 => "utmp-path0",
            D4fMut::WatchMax => "watch-max", D4fMut::WksNi => "wks-ni",
        }
    }
    pub fn family(&self) -> &'static str {
        match self {
            D4fMut::Relisten16 => "inetd-relisten",
            D4fMut::Grace2 | D4fMut::Reap30 => "inetd-terminate",
            D4fMut::IprawHdr6 | D4fMut::UdpHdr8 | D4fMut::SockMask => "w5100",
            D4fMut::PollMax | D4fMut::PollDisable | D4fMut::PollCap => "poll-chunk",
            D4fMut::Fork126 | D4fMut::Notfound127 => "fork-rc",
            D4fMut::NiceClampLo | D4fMut::NiceClampHi | D4fMut::NiceLimit | D4fMut::NiceDefault10 => "nice",
            _ => "config-tokens",
        }
    }
    fn index(&self) -> usize {
        match self {
            D4fMut::Clean => 0, D4fMut::Relisten16 => 1, D4fMut::Grace2 => 2,
            D4fMut::Reap30 => 3, D4fMut::IprawHdr6 => 4, D4fMut::UdpHdr8 => 5,
            D4fMut::SockMask => 6, D4fMut::PollMax => 7, D4fMut::PollDisable => 8,
            D4fMut::PollCap => 9, D4fMut::Fork126 => 10, D4fMut::Notfound127 => 11,
            D4fMut::NiceClampLo => 12, D4fMut::NiceClampHi => 13, D4fMut::NiceLimit => 14,
            D4fMut::NiceDefault10 => 15, D4fMut::LoginNo => 16, D4fMut::UtmpPath0 => 17,
            D4fMut::WatchMax => 18, D4fMut::WksNi => 19,
        }
    }
}
fn one(src: &str, old: &str, new: &str) -> Result<String, String> {
    if src.matches(old).count() != 1 { return Err(format!("anchor {:?} not unique ({})", old, src.matches(old).count())); }
    Ok(src.replacen(old, new, 1))
}
pub fn mutated(mode: D4fMut, rel: &str, src: &str) -> Result<String, String> {
    match (mode, rel) {
        (D4fMut::Clean, _) => Ok(src.to_string()),
        (D4fMut::Relisten16, REL_INETD) => one(src, "for (tries = 0; tries < 16; ++tries) {", "for (tries = 0; tries < 1; ++tries) {"),
        (D4fMut::Grace2, REL_INETD) => one(src, "#define INETD_GRACE_TICKS 2", "#define INETD_GRACE_TICKS 30"),
        (D4fMut::Reap30, REL_INETD) => one(src, "#define INETD_REAP_TICKS 30", "#define INETD_REAP_TICKS 2"),
        (D4fMut::IprawHdr6, REL_W5100) => one(src, "ldx #6                  ; IPRAW (A2-1636): IP(4), length(2), the IP payload", "ldx #8                  ; IPRAW (A2-1636): IP(4), length(2), the IP payload"),
        (D4fMut::UdpHdr8, REL_W5100) => one(src, "; X = hdrlen = 8 (UDP) or 6 (IPRAW).", "; X = hdrlen = 6 (UDP) or 6 (IPRAW)."),
        (D4fMut::SockMask, REL_W5100) => one(src, "@udp:   and #$0F               ; SOCK_UDP $22 and SOCK_IPRAW $32 both end in 2\n        cmp #2", "@udp:   and #$0F               ; SOCK_UDP $22 and SOCK_IPRAW $32 both end in 2\n        cmp #3"),
        (D4fMut::PollMax, REL_CRTIDLE) => one(src, "#define CI_POLL_MS_MAX 30000", "#define CI_POLL_MS_MAX 3000"),
        (D4fMut::PollDisable, REL_CRTIDLE) => one(src, "    if (!timeout_s)\n        return -1;", "    if (!timeout_s)\n        return 0;"),
        (D4fMut::PollCap, REL_CRTIDLE) => one(src, "    if (left >= (unsigned long)CI_POLL_MS_MAX * CI_TICKS_PER_SEC / 1000UL)\n        return CI_POLL_MS_MAX;", "    if (left >= (unsigned long)CI_POLL_MS_MAX * CI_TICKS_PER_SEC / 1000UL)\n        return (int16_t)(left * 1000UL / CI_TICKS_PER_SEC);"),
        (D4fMut::Fork126, REL_MSH) => one(src, "else { build_envp(); execve(cmd_path, av + 1, env_tab); rc = 126; }", "else { build_envp(); execve(cmd_path, av + 1, env_tab); rc = 1; }"),
        (D4fMut::Notfound127, REL_MSH) => one(src, "if (!find_cmd(av[1], cmd_path)) { err2(av[1], \": not found\"); rc = 127; }", "if (!find_cmd(av[1], cmd_path)) { err2(av[1], \": not found\"); rc = 126; }"),
        (D4fMut::NiceClampLo, REL_NICECORE) => one(src, "return v < -20 ? -20 : v > 19 ? 19 : v;", "return v < -99 ? -99 : v > 19 ? 19 : v;"),
        (D4fMut::NiceClampHi, REL_NICECORE) => one(src, "return v < -20 ? -20 : v > 19 ? 19 : v;", "return v < -20 ? -20 : v > 99 ? 99 : v;"),
        (D4fMut::NiceLimit, REL_NICECORE) => one(src, "#define NICE_LIMIT       40", "#define NICE_LIMIT       99"),
        (D4fMut::NiceDefault10, REL_NICECORE) => one(src, "default 10) added to the caller's nice", "default 11) added to the caller's nice"),
        (D4fMut::LoginNo, REL_RCCONF) => one(src, "LOGIN_REQUIRED=NO", "LOGIN_REQUIRED=YES"),
        (D4fMut::UtmpPath0, REL_UTMP) => one(src, "#define UTMP_PATH0 \"/var/run/utmp\"", "#define UTMP_PATH0 \"/tmp/utmp\""),
        (D4fMut::WatchMax, REL_WATCH) => one(src, "#define WT_MAX_SECS 3600", "#define WT_MAX_SECS 3601"),
        (D4fMut::WksNi, REL_WKS) => one(src, "NI COMMAND", "NI COMMANX"),
        _ => Ok(src.to_string()),
    }
}

struct D4fBuild { f: D4fFlags }
fn build_at(tree: &Path, mode: D4fMut) -> Result<D4fBuild, String> {
    let rd = |rel: &str| -> Result<String, String> { std::fs::read_to_string(tree.join(rel)).map_err(|e| format!("read {rel}: {e}")) };
    let src = |rel: &str| -> Result<String, String> { mutated(mode, rel, &rd(rel)?) };
    let inetd = src(REL_INETD)?; let w5 = src(REL_W5100)?; let crt = src(REL_CRTIDLE)?;
    let msh = src(REL_MSH)?; let nice = src(REL_NICECORE)?; let rc = src(REL_RCCONF)?;
    let utmp = src(REL_UTMP)?; let watch = src(REL_WATCH)?; let wks = src(REL_WKS)?;
    let _ = src(REL_MSHWRAP)?; let _ = src(REL_BANK1NICE)?;
    let f = D4fFlags {
        relisten16: inetd.contains("for (tries = 0; tries < 16; ++tries) {"),
        grace2: inetd.contains("#define INETD_GRACE_TICKS 2"),
        reap30: inetd.contains("#define INETD_REAP_TICKS 30"),
        ipraw_hdr6: w5.contains("ldx #6                  ; IPRAW (A2-1636): IP(4), length(2), the IP payload"),
        udp_hdr8: w5.contains("; X = hdrlen = 8 (UDP) or 6 (IPRAW)."),
        sock_mask: w5.contains("@udp:   and #$0F               ; SOCK_UDP $22 and SOCK_IPRAW $32 both end in 2\n        cmp #2"),
        poll_max: crt.contains("#define CI_POLL_MS_MAX 30000"),
        poll_disable: crt.contains("    if (!timeout_s)\n        return -1;"),
        poll_cap: crt.contains("    if (left >= (unsigned long)CI_POLL_MS_MAX * CI_TICKS_PER_SEC / 1000UL)\n        return CI_POLL_MS_MAX;"),
        fork126: msh.contains("else { build_envp(); execve(cmd_path, av + 1, env_tab); rc = 126; }"),
        notfound127: msh.contains("if (!find_cmd(av[1], cmd_path)) { err2(av[1], \": not found\"); rc = 127; }"),
        nice_clamp_lo: nice.contains("return v < -20 ? -20 : v > 19 ? 19 : v;"),
        nice_clamp_hi: nice.contains("return v < -20 ? -20 : v > 19 ? 19 : v;"),
        nice_limit: nice.contains("#define NICE_LIMIT       40"),
        nice_default10: nice.contains("default 10) added to the caller's nice"),
        login_no: rc.contains("LOGIN_REQUIRED=NO"),
        utmp_path0: utmp.contains("#define UTMP_PATH0 \"/var/run/utmp\""),
        watch_max: watch.contains("#define WT_MAX_SECS 3600"),
        wks_ni: wks.contains("NI COMMAND"),
    };
    // clamp lo/hi probes share one line; distinguish via mutated text:
    let f = if mode == D4fMut::NiceClampLo { D4fFlags { nice_clamp_lo: false, ..f } } else if mode == D4fMut::NiceClampHi { D4fFlags { nice_clamp_hi: false, ..f } } else { f };
    Ok(D4fBuild { f })
}
fn build(mode: D4fMut) -> Result<D4fBuild, String> { build_at(&d4f_tree()?, mode) }
fn build_for_d4f(mode: D4fMut) -> Result<&'static D4fBuild, String> {
    static B: OnceLock<Vec<OnceLock<Result<D4fBuild, String>>>> = OnceLock::new();
    let b = B.get_or_init(|| (0..=D4F_MUTATIONS.len()).map(|_| OnceLock::new()).collect());
    b[mode.index()].get_or_init(|| build(mode)).as_ref().map_err(|e| e.clone())
}
fn pins_ok() -> bool {
    static P: OnceLock<bool> = OnceLock::new();
    *P.get_or_init(|| match d4f_tree() { Ok(t) => d4f_pins(&t).iter().all(|(_, ok)| *ok), Err(_) => false })
}
pub fn d4f_pins(tree: &Path) -> Vec<(&'static str, bool)> {
    let rd = |rel: &str| std::fs::read(tree.join(rel)).unwrap_or_default();
    let mut v = vec![
        ("inetd.c sha", crate::sha256::sha256_hex(&rd(REL_INETD)) == D4F_INETD_SHA),
        ("w5100.s sha", crate::sha256::sha256_hex(&rd(REL_W5100)) == D4F_W5100_SHA),
        ("mshwrap.c sha", crate::sha256::sha256_hex(&rd(REL_MSHWRAP)) == D4F_MSHWRAP_SHA),
        ("crtidle_core.h sha", crate::sha256::sha256_hex(&rd(REL_CRTIDLE)) == D4F_CRTIDLE_SHA),
        ("bank1_nice.inc sha", crate::sha256::sha256_hex(&rd(REL_BANK1NICE)) == D4F_BANK1NICE_SHA),
        ("nice_core.h sha", crate::sha256::sha256_hex(&rd(REL_NICECORE)) == D4F_NICECORE_SHA),
        ("rc.conf sha", crate::sha256::sha256_hex(&rd(REL_RCCONF)) == D4F_RCCONF_SHA),
        ("watch_core.h sha", crate::sha256::sha256_hex(&rd(REL_WATCH)) == D4F_WATCH_SHA),
        ("utmp.h sha", crate::sha256::sha256_hex(&rd(REL_UTMP)) == D4F_UTMP_SHA),
        ("check-direct-workstation.py sha", crate::sha256::sha256_hex(&rd(REL_WKS)) == D4F_WKS_SHA),
        ("msh.c sha", crate::sha256::sha256_hex(&rd(REL_MSH)) == D4F_MSH_SHA),
    ];
    match build_at(tree, D4fMut::Clean) { Ok(_) => v.push(("build", true)), Err(_) => v.push(("build", false)) }
    v
}

#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct D4fRun { pub passed: bool, pub failure_signature: Option<String>, pub transcript_sha: String }
pub fn run_d4f(case: &D4fCase, mode: D4fMut) -> Result<D4fRun, String> {
    if !pins_ok() { return Err("drive4_master_fold_contract: source pins do not hold".into()); }
    if !case.in_support() { return Err("drive4_master_fold_contract: case out of support".into()); }
    let build = build_for_d4f(mode)?;
    let mut failures: Vec<String> = Vec::new(); let mut got: Vec<String> = Vec::new();
    for (i, inp) in case.inputs.iter().enumerate() {
        let g = model_line(&build.f, inp); let e = expected_line(inp);
        if e != g { failures.push(format!("d4f:line{i}:exp={e}:got={g}")); }
        got.push(g);
    }
    let transcript = format!("mode={}\n{}", mode.tag(), got.join("\n"));
    Ok(D4fRun { passed: failures.is_empty(), failure_signature: failures.first().cloned(), transcript_sha: crate::sha256::sha256_hex(transcript.as_bytes()) })
}
pub fn run_d4f_clean(case: &D4fCase, _mutate: bool) -> Result<D4fRun, String> { run_d4f(case, D4fMut::Clean) }
pub fn d4f_witness_case() -> D4fCase { D4fCase { inputs: crate::case::d4f_witness_inputs() } }

#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct D4fMutantAudit { pub mutant: String, pub family: String, pub killed: bool, pub killed_by: String }
fn d4f_sig_kind(killed_by: &str) -> String {
    if killed_by == "survived" { "survived".to_string() }
    else if killed_by.starts_with("build-error:") { "build-error".to_string() }
    else { killed_by.split(':').nth(1).unwrap_or("fail").to_string() }
}
pub fn d4f_audit_line(a: &D4fMutantAudit) -> String { format!("d4f: mutation {} killed={} sig={}", a.mutant, a.killed, d4f_sig_kind(&a.killed_by)) }
pub fn d4f_mutation_audit() -> Vec<D4fMutantAudit> {
    static A: OnceLock<Vec<D4fMutantAudit>> = OnceLock::new();
    A.get_or_init(|| {
        let case = d4f_witness_case();
        D4F_MUTATIONS.iter().map(|&m| {
            let (killed, by) = match run_d4f(&case, m) {
                Ok(r) if !r.passed => (true, r.failure_signature.unwrap_or_else(|| "witness".into())),
                Ok(_) => (false, "survived".to_string()),
                Err(e) => (true, format!("build-error:{e}")),
            };
            D4fMutantAudit { mutant: m.tag().to_string(), family: m.family().to_string(), killed, killed_by: by }
        }).collect()
    }).clone()
}
pub fn write_audit_json(audit: &[D4fMutantAudit], path: &Path) -> Result<(), String> {
    let s = serde_json::to_string_pretty(audit).map_err(|e| e.to_string())?;
    std::fs::write(path, s).map_err(|e| e.to_string())
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn clean_witness_passes() {
        let case = d4f_witness_case();
        assert!(case.in_support(), "witness out of support");
        let r = run_d4f(&case, D4fMut::Clean).expect("run");
        assert!(r.passed, "clean witness failed: {:?}", r.failure_signature);
    }
    #[test]
    fn mutations_all_killed_with_audit() {
        clean_witness_passes();
        let audit = d4f_mutation_audit();
        assert_eq!(audit.len(), D4F_MUTATIONS.len());
        assert!(audit.len() >= 12);
        for a in &audit {
            eprintln!("{}", d4f_audit_line(a));
            assert!(a.killed, "mutation {} survived ({})", a.mutant, a.killed_by);
            assert!(!a.killed_by.starts_with("build-error:"), "{} build-error kill: {}", a.mutant, a.killed_by);
            assert!(!a.killed_by.starts_with("d4f:struct:"), "{} struct-only kill: {}", a.mutant, a.killed_by);
        }
        let families: BTreeSet<&str> = audit.iter().map(|a| a.family.as_str()).collect();
        assert!(families.len() >= 4, "families: {families:?}");
    }
}

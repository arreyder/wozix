//! ROCK-72 `maux_resolve_route` (A2-1380): pin the A2-1374
//! (`2fe464ba`, read-only sibling `a2-1374`) shared Linux-style
//! resolver and route table, HOST-side, 0 production guest bytes.
//!
//! The DUT is the real pure-C core from the pinned tree:
//! `sdk/maux/include/route_core.h` (`7fb4cb43…`) and
//! `sdk/maux/include/resolve_core.h` (`f06d458d…`), with the
//! `ipv4_text.h`/`ipv4_core.h`/`dns_core.h`/`vjhc.h` dependency
//! closure all SHA-pinned. A generated case compiles a temp copy of the
//! with host `gcc` (`-Wall -Wextra -Werror`) and drives the real
//! functions through a small transcript protocol; an independent Rust
//! model reimplements every pinned routine and compares line-by-line:
//!
//! * route: `rt_parse` (CIDR/netmask/metric/via/src, host-bit
//!   masking, malformed-line rejection), `rt_lookup` (longest prefix,
//!   metric tie, exact-tie file order, interface eligibility, the
//!   single-chip fallback only when exactly one chip is up),
//!   `rt_sl0_routes` netd.conf synthesis, `rt_ifaces_from_dmesg`,
//!   `rt_format_table`/`rt_format_get` text and bounds;
//! * resolver: `rc_hosts_lookup` (comments, aliases, case-insensitive
//!   whole fields, CRLF, caps/truncation), `rc_resolv_parse` (first
//!   `nameserver` wins, later lines validated, `search` caps),
//!   `rc_candidates`/`rc_candidate` assembly, `rc_dns_build_a` (byte-identical to the
//!   pinned `dns_build_query`), `rc_dns_first_a` (compressed-name A
//!   reply accepted; wrong id/name, NXDOMAIN, TC, no-question and
//!   truncated/MALFORMED packets rejected) through `dns_read_name`.
//!
//! The artifacts are pinned too: `build/bin/maux-llvm/route.bin`
//! (`6ff79b66…`, 27,586 B) and `host.bin` (`76cb7b2d…`, 21,210 B),
//! plus the exact machine-code slice of every linked symbol the
//! A2-1374 handback named (`rt_parse` `$44F7` …, `rc_dns_build_a`
//! `$2985` …, file offset = VMA - `$0800`). The two A2-1374 flat-gcc
//! host suites are the oracle of record and stay pinned by SHA
//! (111 resolve + 93 route checks).
//!
//! 34 targeted header mutations (prefix/mask math, keyword and
//! register parsing, metric/order selection, fallback gating, dmesg
//! tag scan, sl0 synthesis, table/get text, hosts/resolv parsing,
//! candidate assembly, query build, reply acceptance) must all be
//! killed by the witness bundle; signatures are `mrr:<kind>`.
//!
//! Checks: `pin`, `witness`, `model`, `replay`.

use crate::case::{MrrCase, MrrInput};
use serde::{Deserialize, Serialize};
use std::path::{Path, PathBuf};
use std::process::{Command, Stdio};
use std::sync::atomic::{AtomicU64, Ordering};
use std::sync::OnceLock;

// ---- pinned A2-1374 sources and artifacts (2fe464ba) ----

/// `sdk/maux/include/route_core.h` at A2-1374 `2fe464ba`.
pub const MRR_ROUTE_CORE_H_SHA: &str =
    "7fb4cb4390b062d17d4f966eb21f90a81d6d54b45f2dbf2b6865ca6b221230c0";
/// `sdk/maux/include/resolve_core.h` at A2-1374 `2fe464ba`.
pub const MRR_RESOLVE_CORE_H_SHA: &str =
    "f06d458dc199197e75d4a78e519958e87b063d554de668754f45e0ebe88eca7b";
/// `sdk/maux/include/ipv4_text.h` (the shared dotted-quad codec).
pub const MRR_IPV4_TEXT_H_SHA: &str =
    "723e327e8d26050bcad5c2718a9d935b37ea8f6c0b77606368079e94c519fb9d";
/// `os/maux/netd/ipv4_core.h` (`ip4_addr`, netd types).
pub const MRR_IPV4_CORE_H_SHA: &str =
    "6dc1a6fe7dc209775ca4fe669e6126c4355212a0053abd25d6db5c0e5f7e6436";
/// `os/maux/netd/dns_core.h` (the shared RFC 1035 codec).
pub const MRR_DNS_CORE_H_SHA: &str =
    "462d77a7dc6480d30fa28bbc4867c9d0ef246c86e25c173b8cae2f08fd012278";
/// `os/maux/netd/vjhc.h` (included by `ipv4_core.h`).
pub const MRR_VJHC_H_SHA: &str =
    "155885dd3d55553912b98f5c608c19225ee7ecdc97593f820bfd2d769f171ee7";
/// `sdk/maux/common/route_host_test.c` (the A2-1374 route oracle, 93 checks).
pub const MRR_ROUTE_HOST_TEST_SHA: &str =
    "bf98980de2c37e46c13542204287c53ecb6b52026f7072620ddd81eccc3147b4";
/// `sdk/maux/common/resolve_host_test.c` (the resolver oracle, 111 checks).
pub const MRR_RESOLVE_HOST_TEST_SHA: &str =
    "d890fad49cfada3784db8517da25bb7ac354d98d4399fe05329268b2c9706ec2";
/// `build/bin/maux-llvm/route.bin` (27,586 B, `route` tool).
pub const MRR_ROUTE_BIN_SHA: &str =
    "6ff79b6633cc75ce4df7db8b439da9096f07923aa65d8ba3f2a251329e768b83";
/// `build/bin/maux-llvm/host.bin` (21,210 B, `host` tool).
pub const MRR_HOST_BIN_SHA: &str =
    "76cb7b2d9005b4274ad79c5b0ed85511f39024b39176e47f3e1960b9deedb0ee";

/// Machine-code slices of the linked A2-1374 symbols, as
/// `(name, VMA, len, sha256)`; the userland binaries load at `$0800`,
/// so the file offset is `VMA - 0x800` (verified against the `.map`
/// and the ELF program headers of the retained build).
const MRR_ROUTE_SYMBOLS: [(&str, u16, usize, &str); 9] = [
    ("rt_parse", 0x44F7, 0x75D, "116f9d87aff94ba144c01d9f232297243fed3a0bf5fe043594246aac6136554d"),
    ("rt_lookup", 0x5696, 0x2B4, "46578b7a8b983133423d2def9151f0fecf510587f540721a9b20cb71deda1a8b"),
    ("rt_format_table", 0x2521, 0x361, "cee252c23a9d7c0687eed73391ff11ddb87b229dee31cd77c43ae95ae8b40495"),
    ("rt_format_get", 0x2882, 0x28B, "9b85a8a4d40f3d17ab7da037b7f4c6c7e716cffe916e64b520bfea6adfc6e138"),
    ("rt_sl0_routes", 0x4C54, 0x4C8, "210451c0e0556f4ac27b65d0c491b546985e7ffd5f7ee24791c7d604de25f501"),
    ("rt_ifaces_from_dmesg", 0x42E7, 0xE0, "905d4e1f2f1675c965539f1145d734af0af5b1d11e67ae9c5589b328bdbe574b"),
    ("maux_route_table", 0x441F, 0xD8, "78e17768b72e171578eca37a0e130ad88ad5cd081a927cc34bfd4cbeb8645833"),
    ("maux_route_pick", 0x55D4, 0xC2, "3b188323d0b7103976220341749d77fd4a9fb4ca3fe23113f000573f5e4502c6"),
    ("maux_ifaces_up", 0x41BF, 0x61, "35920f3f76f09f9d04634997a4d1168ccec78a73a6fb3b7f6fa187600f84bebe"),
];
const MRR_HOST_SYMBOLS: [(&str, u16, usize, &str); 7] = [
    ("resolve_list", 0x144B, 0x7BB, "cdff6d54ed22924e822ec4e9296a0dfd2afb703d73c719108a771f5016c65051"),
    ("chip_dns", 0x1E48, 0x52C, "cc60c162942432c42eb5c18f69716c0f87a6bd9cdb71c2659d820bcfe015679a"),
    ("rc_resolv_parse", 0x241B, 0x393, "3cab5a440bf296395b521fa3cc0b36af981eb479fcee6a994b4e653cf10dff75"),
    ("read_file", 0x2374, 0xA7, "8152c1ea53f89f939d0e9665e41868ce1049950a51da8fbfcea3d20270807b4c"),
    ("rc_dns_first_a", 0x2BA4, 0x304, "f1b94ca3609b2dab4ba7c28fab6bfbb6c45f138fd6038e3fbbb981d91500f48c"),
    ("rc_dns_build_a", 0x2985, 0x20C, "2af37185e202d9de7dc4dcaa102b587d1c8c2897d9d747a6716c93ff37d5fa73"),
    ("rc_hosts_lookup", 0x3354, 0x269, "a4b49aa1d16fc5e20c97da02ad7b0aaee8f5168013a8468c8da75c2a5292a39c"),
];

/// Userland flat binaries load at `$0800` (`.maux_entry`).
const MRR_LOAD_BASE: u16 = 0x0800;

// ---- tree resolution ----

/// Resolve the pinned a2-1374 tree (`$A2_MRR_TREE`, sibling
/// `a2-1374`, then root) by the `route_core.h` pin.
pub fn mrr_tree() -> Result<PathBuf, String> {
    let mut cands: Vec<PathBuf> = Vec::new();
    if let Ok(p) = std::env::var("A2_MRR_TREE") {
        cands.push(PathBuf::from(p));
    }
    let root = crate::driver::root();
    if let Some(parent) = root.parent() {
        cands.push(parent.join("a2-1374"));
    }
    cands.push(root);
    let mut tried = Vec::new();
    for p in cands {
        let bytes = std::fs::read(p.join("sdk/maux/include/route_core.h")).unwrap_or_default();
        if crate::sha256::sha256_hex(&bytes) == MRR_ROUTE_CORE_H_SHA {
            return Ok(p);
        }
        tried.push(p.display().to_string());
    }
    Err(format!(
        "no pinned maux_resolve_route tree ({}); set A2_MRR_TREE",
        tried.join(", ")
    ))
}

fn rd(tree: &Path, rel: &str) -> Vec<u8> {
    std::fs::read(tree.join(rel)).unwrap_or_default()
}

fn slice_pin(buf: &[u8], vma: u16, len: usize, want: &str) -> bool {
    let off = (vma as usize).wrapping_sub(MRR_LOAD_BASE as usize);
    buf.len() >= off + len && crate::sha256::sha256_hex(&buf[off..off + len]) == want
}

/// Fail-closed source, oracle, artifact and linked-symbol-slice pins.
pub fn mrr_pins(tree: &Path) -> Vec<(&'static str, bool)> {
    let route_h = rd(tree, "sdk/maux/include/route_core.h");
    let resolve_h = rd(tree, "sdk/maux/include/resolve_core.h");
    let ipv4_text = rd(tree, "sdk/maux/include/ipv4_text.h");
    let ipv4_core = rd(tree, "os/maux/netd/ipv4_core.h");
    let dns_core = rd(tree, "os/maux/netd/dns_core.h");
    let vjhc = rd(tree, "os/maux/netd/vjhc.h");
    let route_test = rd(tree, "sdk/maux/common/route_host_test.c");
    let resolve_test = rd(tree, "sdk/maux/common/resolve_host_test.c");
    let route_bin = rd(tree, "build/bin/maux-llvm/route.bin");
    let host_bin = rd(tree, "build/bin/maux-llvm/host.bin");
    let sha = crate::sha256::sha256_hex;
    let mut pins: Vec<(&'static str, bool)> = vec![
        ("route_core.h", sha(&route_h) == MRR_ROUTE_CORE_H_SHA),
        ("resolve_core.h", sha(&resolve_h) == MRR_RESOLVE_CORE_H_SHA),
        ("ipv4_text.h", sha(&ipv4_text) == MRR_IPV4_TEXT_H_SHA),
        ("ipv4_core.h", sha(&ipv4_core) == MRR_IPV4_CORE_H_SHA),
        ("dns_core.h", sha(&dns_core) == MRR_DNS_CORE_H_SHA),
        ("vjhc.h", sha(&vjhc) == MRR_VJHC_H_SHA),
        ("route_host_test.c", sha(&route_test) == MRR_ROUTE_HOST_TEST_SHA),
        ("resolve_host_test.c", sha(&resolve_test) == MRR_RESOLVE_HOST_TEST_SHA),
        ("route.bin", sha(&route_bin) == MRR_ROUTE_BIN_SHA),
        ("host.bin", sha(&host_bin) == MRR_HOST_BIN_SHA),
    ];
    for (name, vma, len, want) in MRR_ROUTE_SYMBOLS {
        pins.push((name, slice_pin(&route_bin, vma, len, want)));
    }
    for (name, vma, len, want) in MRR_HOST_SYMBOLS {
        pins.push((name, slice_pin(&host_bin, vma, len, want)));
    }
    let resolve_src = String::from_utf8_lossy(&resolve_h).into_owned();
    let route_src = String::from_utf8_lossy(&route_h).into_owned();
    pins.push((
        "anchors_route",
        route_src.contains("static MAUX_NOINLINE int rt_lookup(")
            && route_src.contains("(chips & (chips - 1u)) == 0")
            && route_src.contains("r->dst = ip & mask;")
            && route_src.contains("r->metric = 200;"),
    ));
    pins.push((
        "anchors_resolve",
        resolve_src.contains("static MAUX_NOINLINE int rc_hosts_lookup(")
            && resolve_src.contains("if (!r->has_ns && rc_tok(text, eol, &p, v, sizeof v) > 0 &&")
            && resolve_src.contains("static MAUX_NOINLINE int rc_dns_build_a(")
            && resolve_src.contains("static MAUX_NOINLINE int rc_dns_first_a("),
    ));
    pins
}

// ---- mutations ----

/// One verbatim header patch (a temp copy only; the pinned bytes are
/// never touched).
struct PatchSpec {
    resolve: bool,
    needle: &'static str,
    repl: &'static str,
}

/// Target the single occurrence of `needle`; fail closed when missing
/// or ambiguous.
fn patch_unique(src: &str, needle: &str, repl: &str) -> Result<String, String> {
    let hits = src.matches(needle).count();
    if hits == 0 {
        return Err(format!("patch_unique: needle not found: {needle:?}"));
    }
    if hits > 1 {
        return Err(format!("patch_unique: needle not unique: {needle:?} ({hits} hits)"));
    }
    Ok(src.replacen(needle, repl, 1))
}

/// One mutation of the pinned route/resolver core contracts.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "snake_case")]
pub enum MrrMut {
    Clean,
    MaskShift,
    MaskContig,
    MetricInverted,
    FallbackBoth,
    EligibleOff,
    PrefixRange,
    MaskContigParse,
    HostMask,
    UnknownKeyword,
    UnknownIface,
    DmesgSlot,
    Sl0Metric,
    Sl0Mask,
    Sl0Gw,
    TableFlags,
    TableMetric,
    GetVia,
    GetSrc,
    EqCiFold,
    TokOver,
    TokCrDelim,
    ResolvLastNs,
    ResolvSearchCap,
    BuildId,
    BuildQd,
    BuildLabel,
    BuildTrail,
    FirstId,
    FirstRcode,
    FirstTc,
    FirstQd,
    FirstQname,
    FirstRdlen,
    Candidate,
}

const MRR_MUT_COUNT: usize = 35;

pub const MRR_MUTATIONS: [MrrMut; MRR_MUT_COUNT - 1] = [
    MrrMut::MaskShift,
    MrrMut::MaskContig,
    MrrMut::MetricInverted,
    MrrMut::FallbackBoth,
    MrrMut::EligibleOff,
    MrrMut::PrefixRange,
    MrrMut::MaskContigParse,
    MrrMut::HostMask,
    MrrMut::UnknownKeyword,
    MrrMut::UnknownIface,
    MrrMut::DmesgSlot,
    MrrMut::Sl0Metric,
    MrrMut::Sl0Mask,
    MrrMut::Sl0Gw,
    MrrMut::TableFlags,
    MrrMut::TableMetric,
    MrrMut::GetVia,
    MrrMut::GetSrc,
    MrrMut::EqCiFold,
    MrrMut::TokOver,
    MrrMut::TokCrDelim,
    MrrMut::ResolvLastNs,
    MrrMut::ResolvSearchCap,
    MrrMut::BuildId,
    MrrMut::BuildQd,
    MrrMut::BuildLabel,
    MrrMut::BuildTrail,
    MrrMut::FirstId,
    MrrMut::FirstRcode,
    MrrMut::FirstTc,
    MrrMut::FirstQd,
    MrrMut::FirstQname,
    MrrMut::FirstRdlen,
    MrrMut::Candidate,
];

impl MrrMut {
    pub fn tag(self) -> &'static str {
        match self {
            MrrMut::Clean => "clean",
            MrrMut::MaskShift => "mask-shift",
            MrrMut::MaskContig => "mask-contig",
            MrrMut::MetricInverted => "metric-inverted",
            MrrMut::FallbackBoth => "fallback-both",
            MrrMut::EligibleOff => "eligible-off",
            MrrMut::PrefixRange => "prefix-range",
            MrrMut::MaskContigParse => "mask-contig-parse",
            MrrMut::HostMask => "host-mask",
            MrrMut::UnknownKeyword => "unknown-keyword",
            MrrMut::UnknownIface => "unknown-iface",
            MrrMut::DmesgSlot => "dmesg-slot",
            MrrMut::Sl0Metric => "sl0-metric",
            MrrMut::Sl0Mask => "sl0-mask",
            MrrMut::Sl0Gw => "sl0-gw",
            MrrMut::TableFlags => "table-flags",
            MrrMut::TableMetric => "table-metric",
            MrrMut::GetVia => "get-via",
            MrrMut::GetSrc => "get-src",
            MrrMut::EqCiFold => "eq-ci-fold",
            MrrMut::TokOver => "tok-over",
            MrrMut::TokCrDelim => "tok-cr-delim",
            MrrMut::ResolvLastNs => "resolv-last-ns",
            MrrMut::ResolvSearchCap => "resolv-search-cap",
            MrrMut::BuildId => "build-id",
            MrrMut::BuildQd => "build-qd",
            MrrMut::BuildLabel => "build-label",
            MrrMut::BuildTrail => "build-trail",
            MrrMut::FirstId => "first-id",
            MrrMut::FirstRcode => "first-rcode",
            MrrMut::FirstTc => "first-tc",
            MrrMut::FirstQd => "first-qd",
            MrrMut::FirstQname => "first-qname",
            MrrMut::FirstRdlen => "first-rdlen",
            MrrMut::Candidate => "candidate",
        }
    }

    fn index(self) -> usize {
        if self == MrrMut::Clean { 0 } else { MRR_MUTATIONS.iter().position(|m| *m == self).map(|i| i + 1).unwrap_or(0) }
    }

    fn patch(self) -> Option<PatchSpec> {
        let spec = |resolve: bool, needle: &'static str, repl: &'static str| Some(PatchSpec { resolve, needle, repl });
        match self {
            MrrMut::Clean => None,
            MrrMut::MaskShift => spec(false, "(ip4_addr)(0xFFFFFFFFu << (32 - prefix))", "(ip4_addr)(0xFFFFFFFFu << (31 - prefix))"),
            MrrMut::MaskContig => spec(false, "if (seen_zero)\n                return -1;", "if (seen_zero)\n                return prefix + 1;"),
            MrrMut::MetricInverted => spec(false, "(r->prefix == tab[best].prefix && r->metric < tab[best].metric)", "(r->prefix == tab[best].prefix && r->metric > tab[best].metric)"),
            MrrMut::FallbackBoth => spec(false, "(chips & (chips - 1u)) == 0", "(chips & (chips - 1u)) != 0"),
            MrrMut::EligibleOff => spec(false, "if (!(r->iface & ifaces_up))\n            continue;\n        if ((dst & r->mask) != r->dst)", "if (0)\n            continue;\n        if ((dst & r->mask) != r->dst)"),
            MrrMut::PrefixRange => spec(false, "if (pfx < 0 || pfx > 32)", "if (pfx < 0 || pfx > 64)"),
            MrrMut::MaskContigParse => spec(false, "pfx = rt_prefix_from_mask(mask);\n                if (pfx < 0) {", "pfx = rt_prefix_from_mask(mask);\n                if (0) {"),
            MrrMut::HostMask => spec(false, "r.dst &= r.mask;", "r.dst |= r.mask;"),
            MrrMut::UnknownKeyword => spec(false, "ok = 0;     /* unknown keyword: skip the whole line */", "(void)0;"),
            MrrMut::UnknownIface => spec(false, "bit = tl > 0 ? rt_iface_bit(tok) : 0;", "bit = tl > 0 ? (rt_iface_bit(tok) == 0 ? 1 : rt_iface_bit(tok)) : 0;"),
            MrrMut::DmesgSlot => spec(false, "if (c >= '1' && c <= '7')\n                mask |= MAUX_IFACE_W5100;", "if (c >= '1' && c <= '9')\n                mask |= MAUX_IFACE_W5100;"),
            MrrMut::Sl0Metric => spec(false, "r->metric = 200;", "r->metric = 100;"),
            MrrMut::Sl0Mask => spec(false, "r->dst = ip & mask;", "r->dst = ip;"),
            MrrMut::Sl0Gw => spec(false, "r->gateway = gw;", "r->gateway = 0;"),
            MrrMut::TableFlags => spec(false, "r->gateway ? \"  UG  \" : \"  U   \"", "r->gateway ? \"  U   \" : \"  UG  \""),
            MrrMut::TableMetric => spec(false, "if (v >= 100 && used + 1 < cap)", "if (0 && used + 1 < cap)"),
            MrrMut::GetVia => spec(false, "if (r->gateway) {", "if (0) {"),
            MrrMut::GetSrc => spec(false, "if (r->has_src) {", "if (0) {"),
            MrrMut::EqCiFold => spec(true, "if (rc_lower(*a) != rc_lower(*b))", "if (*a != *b)"),
            MrrMut::TokOver => spec(true, "over = 1;", "over = 0;"),
            MrrMut::TokCrDelim => spec(true, "while (i < end && text[i] != ' ' && text[i] != '\\t' && text[i] != '\\r')", "while (i < end && text[i] != ' ' && text[i] != '\\t')"),
            MrrMut::ResolvLastNs => spec(true, "if (!r->has_ns && rc_tok(text, eol, &p, v, sizeof v) > 0 &&", "if (rc_tok(text, eol, &p, v, sizeof v) > 0 &&"),
            MrrMut::ResolvSearchCap => spec(true, "r->nsearch < RC_SEARCH_MAX", "r->nsearch < 2"),
            MrrMut::BuildId => spec(true, "out[0] = (unsigned char)(id >> 8);", "out[0] = (unsigned char)id;"),
            MrrMut::BuildQd => spec(true, "out[4] = 0; out[5] = 1;", "out[4] = 0; out[5] = 2;"),
            MrrMut::BuildLabel => spec(true, "out[n++] = (unsigned char)len;", "out[n++] = (unsigned char)(len + 1);"),
            MrrMut::BuildTrail => spec(true, "if (!*p)\n                return -1;              /* a trailing dot */", "if (!*p)\n                return n;"),
            MrrMut::FirstId => spec(true, "if ((((unsigned)p[0] << 8) | p[1]) != id)", "if (0)"),
            MrrMut::FirstRcode => spec(true, "if ((p[3] & 0x0F) != 0)", "if (0)"),
            MrrMut::FirstTc => spec(true, "if (!(p[2] & 0x80) || (p[2] & 0x02))", "if (!(p[2] & 0x80))"),
            MrrMut::FirstQd => spec(true, "if (qd < 1)", "if (qd < 0)"),
            MrrMut::FirstQname => spec(true, "if (i == 0 && !rc_eq_ci(name, qname))", "if (0)"),
            MrrMut::FirstRdlen => spec(true, "if (off + rrlen > len)", "if (off + rrlen > len + 4)"),
            MrrMut::Candidate => spec(true, "return (strchr(name, '.') != 0 || r->nsearch == 0) ? 1 : r->nsearch + 1;", "return (strchr(name, '.') == 0 || r->nsearch == 0) ? 1 : r->nsearch + 1;"),
        }
    }
}

// ---- driver C (host gcc) ----

const DRIVER_C: &str = r##"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "sdk/maux/include/route_core.h"
#include "sdk/maux/include/resolve_core.h"

static char line[16384];
static char ta[4096], tb[2048];
static unsigned char nc[512], pk[512];
static char ob[1024];
static maux_route tab[RT_MAX], o;
static rc_resolv rv;

static int unhex(const char *s, unsigned char *out, int cap) {
    int n = 0;
    while (s[0] && s[1]) {
        int i, hv = -1;
        for (i = 0; i < 2; i++) {
            int c = (unsigned char)s[i], v;
            if (c >= '0' && c <= '9') v = c - '0';
            else if (c >= 'a' && c <= 'f') v = c - 'a' + 10;
            else if (c >= 'A' && c <= 'F') v = c - 'A' + 10;
            else return -1;
            if (i == 0) hv = v; else v = (hv << 4) | v;
            if (i == 1) { if (n >= cap) return -1; out[n++] = (unsigned char)v; }
        }
        s += 2;
    }
    if (s[0]) return -1;
    return n;
}

static int hexin(char *s, unsigned char *out, int cap) {
    if (!s) return -2;
    if (!strcmp(s, "-")) return 0;
    return unhex(s, out, cap);
}

/* Decoded C-string field: NUL-terminate at the decoded length so later
   string consumers never see stale bytes from a previous opcode. */
static int hexstr(char *s, unsigned char *out, int cap) {
    int n = hexin(s, out, cap);
    if (n >= 0) out[n] = 0;
    return n;
}

static void ph(const unsigned char *b, int n) {
    int i;
    if (n <= 0) { printf("-"); return; }
    for (i = 0; i < n; i++) printf("%02x", b[i]);
}

static void pr_route(const maux_route *r) {
    printf("%08x %08x %08x %08x %u %u %u %u %s",
           (unsigned)r->dst, (unsigned)r->mask, (unsigned)r->gateway, (unsigned)r->src,
           r->prefix, r->iface, r->metric, r->has_src, r->ifname);
}

int main(void) {
    while (fgets(line, sizeof line, stdin)) {
        char *op = strtok(line, " \t\r\n");
        if (!op) continue;
        if (!strcmp(op, "P")) {
            char *ms = strtok(NULL, " \t\r\n"), *tx = strtok(NULL, " \t\r\n");
            int max, m, n, i;
            if (!ms || !tx) { printf("E bad\n"); continue; }
            max = (int)strtol(ms, NULL, 10);
            if (max > RT_MAX) max = RT_MAX;
            if (max < 0) max = 0;
            m = hexin(tx, (unsigned char *)ta, sizeof ta - 1);
            if (m < 0) { printf("E bad\n"); continue; }
            n = rt_parse(ta, m, tab, max);
            printf("P %d\n", n);
            for (i = 0; i < n; i++) { printf("P %d ", i); pr_route(&tab[i]); printf("\n"); }
        } else if (!strcmp(op, "L")) {
            char *is = strtok(NULL, " \t\r\n"), *ds = strtok(NULL, " \t\r\n");
            char *ms = strtok(NULL, " \t\r\n"), *tx = strtok(NULL, " \t\r\n");
            unsigned ifaces; ip4_addr dst; int max, m, n, r;
            if (!is || !ds || !ms || !tx) { printf("E bad\n"); continue; }
            ifaces = (unsigned)strtoul(is, NULL, 10);
            dst = (ip4_addr)strtoul(ds, NULL, 16);
            max = (int)strtol(ms, NULL, 10);
            if (max > RT_MAX) max = RT_MAX;
            if (max < 0) max = 0;
            m = hexin(tx, (unsigned char *)ta, sizeof ta - 1);
            if (m < 0) { printf("E bad\n"); continue; }
            n = rt_parse(ta, m, tab, max);
            r = rt_lookup(tab, n, ifaces, dst, &o);
            if (r < 0) { printf("L -1\n"); }
            else { printf("L %d ", r); pr_route(&o); printf("\n"); }
        } else if (!strcmp(op, "T")) {
            char *is = strtok(NULL, " \t\r\n"), *cs = strtok(NULL, " \t\r\n");
            char *tx = strtok(NULL, " \t\r\n");
            unsigned ifaces; int cap, m, n, rc;
            if (!is || !cs || !tx) { printf("E bad\n"); continue; }
            ifaces = (unsigned)strtoul(is, NULL, 10);
            cap = (int)strtol(cs, NULL, 10);
            if (cap > (int)sizeof ob) cap = (int)sizeof ob;
            if (cap < 0) cap = 0;
            m = hexin(tx, (unsigned char *)ta, sizeof ta - 1);
            if (m < 0) { printf("E bad\n"); continue; }
            n = rt_parse(ta, m, tab, RT_MAX);
            rc = rt_format_table(tab, n, ifaces, ob, cap);
            printf("T %d ", rc); ph((unsigned char *)ob, rc > 0 ? rc : 0); printf("\n");
        } else if (!strcmp(op, "G")) {
            char *ds = strtok(NULL, " \t\r\n"), *is = strtok(NULL, " \t\r\n");
            char *cs = strtok(NULL, " \t\r\n"), *tx = strtok(NULL, " \t\r\n");
            unsigned ifaces; ip4_addr dst; int cap, m, n, lr, rc;
            if (!ds || !is || !cs || !tx) { printf("E bad\n"); continue; }
            dst = (ip4_addr)strtoul(ds, NULL, 16);
            ifaces = (unsigned)strtoul(is, NULL, 10);
            cap = (int)strtol(cs, NULL, 10);
            if (cap > (int)sizeof ob) cap = (int)sizeof ob;
            if (cap < 0) cap = 0;
            m = hexin(tx, (unsigned char *)ta, sizeof ta - 1);
            if (m < 0) { printf("E bad\n"); continue; }
            n = rt_parse(ta, m, tab, RT_MAX);
            lr = rt_lookup(tab, n, ifaces, dst, &o);
            if (lr < 0) { printf("G NA\n"); continue; }
            rc = rt_format_get(dst, &o, ob, cap);
            printf("G %d ", rc); ph((unsigned char *)ob, rc > 0 ? rc : 0); printf("\n");
        } else if (!strcmp(op, "S")) {
            char *ns = strtok(NULL, " \t\r\n"), *ms = strtok(NULL, " \t\r\n");
            char *tx = strtok(NULL, " \t\r\n");
            int n0, max, m, n, i;
            if (!ns || !ms || !tx) { printf("E bad\n"); continue; }
            n0 = (int)strtol(ns, NULL, 10);
            max = (int)strtol(ms, NULL, 10);
            if (n0 < 0) n0 = 0;
            if (n0 > RT_MAX) n0 = RT_MAX;
            if (max > RT_MAX) max = RT_MAX;
            if (max < 0) max = 0;
            m = hexin(tx, (unsigned char *)ta, sizeof ta - 1);
            if (m < 0) { printf("E bad\n"); continue; }
            memset(tab, 0, sizeof tab);
            n = rt_sl0_routes(ta, m, tab, n0, max);
            printf("S %d\n", n);
            for (i = 0; i < n; i++) { printf("S %d ", i); pr_route(&tab[i]); printf("\n"); }
        } else if (!strcmp(op, "D")) {
            char *tx = strtok(NULL, " \t\r\n");
            int m;
            if (!tx) { printf("E bad\n"); continue; }
            m = hexin(tx, (unsigned char *)ta, sizeof ta - 1);
            if (m < 0) { printf("E bad\n"); continue; }
            printf("D %u\n", rt_ifaces_from_dmesg((unsigned char *)ta, (unsigned)m));
        } else if (!strcmp(op, "H")) {
            char *cs = strtok(NULL, " \t\r\n"), *nm = strtok(NULL, " \t\r\n");
            char *tx = strtok(NULL, " \t\r\n");
            int cap, m, n, i; char *p;
            if (!cs || !nm || !tx) { printf("E bad\n"); continue; }
            cap = (int)strtol(cs, NULL, 10);
            if (cap > (int)sizeof ob) cap = (int)sizeof ob;
            if (cap < 0) cap = 0;
            if (hexstr(nm, nc, sizeof nc - 1) < 0) { printf("E bad\n"); continue; }
            m = hexin(tx, (unsigned char *)ta, sizeof ta - 1);
            if (m < 0) { printf("E bad\n"); continue; }
            n = rc_hosts_lookup(ta, (unsigned)m, (const char *)nc, ob, (unsigned)cap);
            printf("H %d\n", n);
            for (p = ob, i = 0; i < n; i++) { printf("H %d %s\n", i, p); p += strlen(p) + 1; }
        } else if (!strcmp(op, "R")) {
            char *tx = strtok(NULL, " \t\r\n");
            int m, h, i;
            if (!tx) { printf("E bad\n"); continue; }
            m = hexin(tx, (unsigned char *)ta, sizeof ta - 1);
            if (m < 0) { printf("E bad\n"); continue; }
            memset(&rv, 0, sizeof rv);
            h = rc_resolv_parse(ta, m, &rv);
            printf("R %d %08x %d\n", h, (unsigned)rv.ns, rv.nsearch);
            for (i = 0; i < rv.nsearch; i++) printf("R %d %s\n", i, rv.search[i]);
        } else if (!strcmp(op, "C")) {
            char *ix = strtok(NULL, " \t\r\n"), *cs = strtok(NULL, " \t\r\n");
            char *nm = strtok(NULL, " \t\r\n"), *tx = strtok(NULL, " \t\r\n");
            int i, cap, m, rc;
            if (!ix || !cs || !nm || !tx) { printf("E bad\n"); continue; }
            i = (int)strtol(ix, NULL, 10);
            cap = (int)strtol(cs, NULL, 10);
            if (cap > (int)sizeof tb) cap = (int)sizeof tb;
            if (cap < 0) cap = 0;
            if (hexstr(nm, nc, sizeof nc - 1) < 0) { printf("E bad\n"); continue; }
            m = hexin(tx, (unsigned char *)ta, sizeof ta - 1);
            if (m < 0) { printf("E bad\n"); continue; }
            memset(&rv, 0, sizeof rv);
            rc_resolv_parse(ta, m, &rv);
            rc = rc_candidate((const char *)nc, &rv, i, tb, cap);
            printf("C %d %d ", rc_candidates((const char *)nc, &rv), rc);
            ph((unsigned char *)tb, rc > 0 ? rc : 0); printf("\n");
        } else if (!strcmp(op, "B") || !strcmp(op, "E")) {
            char *cs = strtok(NULL, " \t\r\n"), *ix = strtok(NULL, " \t\r\n");
            char *nm = strtok(NULL, " \t\r\n");
            int cap, id, rc, q;
            if (!cs || !ix || !nm) { printf("E bad\n"); continue; }
            cap = (int)strtol(cs, NULL, 10);
            if (cap > (int)sizeof tb) cap = (int)sizeof tb;
            if (cap < 0) cap = 0;
            id = (int)strtol(ix, NULL, 16);
            if (hexstr(nm, nc, sizeof nc - 1) < 0) { printf("E bad\n"); continue; }
            if (!strcmp(op, "B")) {
                rc = rc_dns_build_a((const char *)nc, (unsigned)id, (unsigned char *)tb, cap);
                printf("B %d ", rc); ph((unsigned char *)tb, rc > 0 ? rc : 0); printf("\n");
            } else {
                q = dns_build_query((const char *)nc, (unsigned)id, (unsigned char *)tb, cap);
                rc = rc_dns_build_a((const char *)nc, (unsigned)id, (unsigned char *)ob, cap);
                printf("E %d %d %d ", q, rc,
                       (q == rc && q >= 0 && memcmp(tb, ob, (size_t)q) == 0) ? 1 : 0);
                ph((unsigned char *)ob, rc > 0 ? rc : 0); printf("\n");
            }
        } else if (!strcmp(op, "Q")) {
            char *ix = strtok(NULL, " \t\r\n"), *nm = strtok(NULL, " \t\r\n");
            char *tx = strtok(NULL, " \t\r\n");
            int id, m, rc; ip4_addr a = 0;
            if (!ix || !nm || !tx) { printf("E bad\n"); continue; }
            id = (int)strtol(ix, NULL, 16);
            if (hexstr(nm, nc, sizeof nc - 1) < 0) { printf("E bad\n"); continue; }
            m = hexin(tx, pk, sizeof pk);
            if (m < 0) { printf("E bad\n"); continue; }
            rc = rc_dns_first_a(pk, m, (unsigned)id, (const char *)nc, &a);
            printf("Q %d %08x\n", rc ? -1 : 0, (unsigned)a);
        } else {
            printf("E bad\n");
        }
        fflush(stdout);
    }
    return 0;
}
"##;

// ---- build / cache ----

fn build_exe(mode: MrrMut) -> Result<PathBuf, String> {
    let tree = mrr_tree()?;
    let mut route_h = rd(&tree, "sdk/maux/include/route_core.h");
    let mut resolve_h = rd(&tree, "sdk/maux/include/resolve_core.h");
    if crate::sha256::sha256_hex(&route_h) != MRR_ROUTE_CORE_H_SHA
        || crate::sha256::sha256_hex(&resolve_h) != MRR_RESOLVE_CORE_H_SHA
    {
        return Err("mrr: pinned headers drifted".into());
    }
    if let Some(p) = mode.patch() {
        let src = if p.resolve { &mut resolve_h } else { &mut route_h };
        let text = String::from_utf8_lossy(src).into_owned();
        let patched = patch_unique(&text, p.needle, p.repl)
            .map_err(|e| format!("mrr {}: {e}", mode.tag()))?;
        *src = patched.into_bytes();
    }
    let dir = crate::tmp::track_path(std::env::temp_dir().join(format!(
        "a2-ephyra-mrr-build-{}-{}",
        std::process::id(),
        mode.tag()
    )));
    if dir.exists() {
        std::fs::remove_dir_all(&dir).map_err(|e| format!("clean {}: {e}", dir.display()))?;
    }
    for (rel, data) in [
        ("sdk/maux/include/route_core.h", route_h),
        ("sdk/maux/include/resolve_core.h", resolve_h),
        ("sdk/maux/include/ipv4_text.h", rd(&tree, "sdk/maux/include/ipv4_text.h")),
        ("os/maux/netd/ipv4_core.h", rd(&tree, "os/maux/netd/ipv4_core.h")),
        ("os/maux/netd/dns_core.h", rd(&tree, "os/maux/netd/dns_core.h")),
        ("os/maux/netd/vjhc.h", rd(&tree, "os/maux/netd/vjhc.h")),
    ] {
        let path = dir.join(rel);
        std::fs::create_dir_all(path.parent().expect("parent")).map_err(|e| e.to_string())?;
        std::fs::write(&path, data).map_err(|e| e.to_string())?;
    }
    let main = dir.join("driver.c");
    std::fs::write(&main, DRIVER_C).map_err(|e| e.to_string())?;
    let gcc = std::env::var("A2_GCC").unwrap_or_else(|_| "gcc".to_string());
    let exe = dir.join("mrr_driver");
    let st = Command::new(&gcc)
        .args([
            "-std=gnu99",
            "-O1",
            "-Wall",
            "-Wextra",
            "-Werror",
            "-Wno-unused-parameter",
            "-Wno-unused-function",
            "-Wno-unused-variable",
            "-no-pie",
        ])
        .arg(format!("-I{}", dir.display()))
        .arg(&main)
        .arg("-o")
        .arg(&exe)
        .output()
        .map_err(|e| format!("spawn gcc: {e}"))?;
    if !st.status.success() {
        return Err(format!(
            "gcc maux_resolve_route ({}) failed: {}",
            mode.tag(),
            String::from_utf8_lossy(&st.stderr)
        ));
    }
    Ok(exe)
}

fn exe(mode: MrrMut) -> Result<&'static PathBuf, String> {
    static S: [OnceLock<Result<PathBuf, String>>; MRR_MUT_COUNT] =
        [const { OnceLock::new() }; MRR_MUT_COUNT];
    S[mode.index()]
        .get_or_init(|| build_exe(mode))
        .as_ref()
        .map_err(|e| e.clone())
}

// ---- independent Rust model ----

fn hexbytes(b: &[u8]) -> String {
    if b.is_empty() {
        return "-".into();
    }
    let mut s = String::with_capacity(b.len() * 2);
    for &x in b {
        s.push_str(&format!("{x:02x}"));
    }
    s
}

fn m_ip4_parse(s: &[u8]) -> Option<u32> {
    let mut i = 0usize;
    let mut parts = [0u32; 4];
    for p in 0..4 {
        let mut v: u32 = 0;
        let mut digits = 0;
        while i < s.len() && s[i].is_ascii_digit() {
            digits += 1;
            if digits > 3 {
                return None;
            }
            v = v * 10 + (s[i] - b'0') as u32;
            if v > 255 {
                return None;
            }
            i += 1;
        }
        if digits == 0 {
            return None;
        }
        parts[p] = v;
        if p < 3 {
            if i >= s.len() || s[i] != b'.' {
                return None;
            }
            i += 1;
        }
    }
    if i != s.len() {
        return None;
    }
    Some((parts[0] << 24) | (parts[1] << 16) | (parts[2] << 8) | parts[3])
}

fn m_ip4_format(a: u32) -> String {
    format!("{}.{}.{}.{}", a >> 24, (a >> 16) & 0xFF, (a >> 8) & 0xFF, a & 0xFF)
}

fn m_rt_space(c: u8) -> bool {
    c == b' ' || c == b'\t' || c == b'\r'
}

#[derive(Clone, Debug, PartialEq, Eq)]
struct MRt {
    dst: u32,
    mask: u32,
    gateway: u32,
    src: u32,
    prefix: u8,
    iface: u8,
    metric: u8,
    has_src: bool,
    ifname: String,
}

fn rt_zero() -> MRt {
    MRt { dst: 0, mask: 0, gateway: 0, src: 0, prefix: 0, iface: 0, metric: 0, has_src: false, ifname: String::new() }
}

fn m_rt_tok(text: &[u8], end: usize, pos: &mut usize, out: &mut Vec<u8>, cap: usize) -> isize {
    let mut i = *pos;
    let mut n = 0usize;
    out.clear();
    while i < end && m_rt_space(text[i]) {
        i += 1;
    }
    if i >= end || text[i] == b'#' {
        *pos = end;
        return 0;
    }
    while i < end && !m_rt_space(text[i]) {
        if text[i] == b'#' {
            i = end;
            break;
        }
        if n + 1 >= cap {
            return -1;
        }
        out.push(text[i]);
        n += 1;
        i += 1;
    }
    *pos = i;
    n as isize
}

fn m_rt_udec(s: &[u8]) -> i32 {
    let mut v: i32 = 0;
    let mut digits = 0;
    let mut i = 0usize;
    while i < s.len() && s[i].is_ascii_digit() {
        v = v * 10 + (s[i] - b'0') as i32;
        if v > 255 {
            return -1;
        }
        digits += 1;
        i += 1;
    }
    if i == s.len() && digits > 0 { v } else { -1 }
}

fn m_rt_mask_from_prefix(prefix: i32) -> u32 {
    if prefix <= 0 {
        return 0;
    }
    if prefix >= 32 {
        return 0xFFFF_FFFF;
    }
    0xFFFF_FFFFu32 << (32 - prefix)
}

fn m_rt_prefix_from_mask(mask: u32) -> i32 {
    let mut seen_zero = false;
    let mut prefix = 0i32;
    for i in 0..32 {
        let bit = (mask >> (31 - i)) & 1;
        if bit != 0 {
            if seen_zero {
                return -1;
            }
            prefix += 1;
        } else {
            seen_zero = true;
        }
    }
    prefix
}

fn m_rt_iface_bit(name: &[u8]) -> u8 {
    if name == b"w5100" { 1 } else if name == b"cogs" { 2 } else if name == b"sl0" { 4 } else { 0 }
}

fn m_rt_parse(text: &[u8], max: usize) -> Vec<MRt> {
    let len = text.len();
    let mut i = 0usize;
    let mut tab = Vec::new();
    while i < len && tab.len() < max {
        let mut eol = i;
        while eol < len && text[eol] != b'\n' {
            eol += 1;
        }
        let mut p = i;
        let mut ok = true;
        let mut r = rt_zero();
        i = eol + 1;
        let mut tok = Vec::new();
        if m_rt_tok(text, eol, &mut p, &mut tok, 24) <= 0 {
            continue;
        }
        if tok == b"default" {
            r.dst = 0;
            r.mask = 0;
            r.prefix = 0;
        } else {
            let slash = tok.iter().position(|&c| c == b'/');
            let dl = slash.unwrap_or(tok.len());
            if dl < 1 || dl >= 16 {
                continue;
            }
            let dst = match m_ip4_parse(&tok[..dl]) {
                Some(v) => v,
                None => continue,
            };
            r.dst = dst;
            match slash {
                Some(sl) => {
                    let pfx = m_rt_udec(&tok[sl + 1..]);
                    if pfx < 0 || pfx > 32 {
                        continue;
                    }
                    r.prefix = pfx as u8;
                    r.mask = m_rt_mask_from_prefix(pfx);
                    r.dst &= r.mask;
                }
                None => {
                    r.prefix = 32;
                    r.mask = 0xFFFF_FFFF;
                }
            }
        }
        while ok {
            let tl = m_rt_tok(text, eol, &mut p, &mut tok, 24);
            if tl == 0 {
                break;
            }
            if tl < 0 {
                ok = false;
                break;
            }
            if tok == b"dev" {
                let tl2 = m_rt_tok(text, eol, &mut p, &mut tok, 24);
                let bit = if tl2 > 0 { m_rt_iface_bit(&tok) } else { 0 };
                if bit == 0 {
                    ok = false;
                    break;
                }
                r.iface = bit;
                let k = tok.len().min(7);
                r.ifname = String::from_utf8_lossy(&tok[..k]).into_owned();
            } else if tok == b"netmask" {
                let tl2 = m_rt_tok(text, eol, &mut p, &mut tok, 24);
                if tl2 <= 0 {
                    ok = false;
                    break;
                }
                let mask = match m_ip4_parse(&tok) {
                    Some(v) => v,
                    None => {
                        ok = false;
                        break;
                    }
                };
                let pfx = m_rt_prefix_from_mask(mask);
                if pfx < 0 {
                    ok = false;
                    break;
                }
                r.prefix = pfx as u8;
                r.mask = mask;
                r.dst &= mask;
            } else if tok == b"via" {
                let tl2 = m_rt_tok(text, eol, &mut p, &mut tok, 24);
                if tl2 <= 0 {
                    ok = false;
                    break;
                }
                match m_ip4_parse(&tok) {
                    Some(v) => r.gateway = v,
                    None => {
                        ok = false;
                        break;
                    }
                }
            } else if tok == b"metric" {
                let tl2 = m_rt_tok(text, eol, &mut p, &mut tok, 24);
                if tl2 <= 0 {
                    ok = false;
                    break;
                }
                let m = m_rt_udec(&tok);
                if m < 0 {
                    ok = false;
                    break;
                }
                r.metric = m as u8;
            } else if tok == b"src" {
                let tl2 = m_rt_tok(text, eol, &mut p, &mut tok, 24);
                if tl2 <= 0 {
                    ok = false;
                    break;
                }
                match m_ip4_parse(&tok) {
                    Some(v) => {
                        r.src = v;
                        r.has_src = true;
                    }
                    None => {
                        ok = false;
                        break;
                    }
                }
            } else {
                ok = false;
                break;
            }
        }
        if !ok || r.iface == 0 {
            continue;
        }
        tab.push(r);
    }
    tab
}

fn m_rt_lookup(tab: &[MRt], ifaces: u32, dst: u32) -> (i32, MRt) {
    let mut best: Option<usize> = None;
    for (i, r) in tab.iter().enumerate() {
        if r.iface as u32 & ifaces == 0 {
            continue;
        }
        if (dst & r.mask) != r.dst {
            continue;
        }
        let take = match best {
            None => true,
            Some(b) => {
                r.prefix > tab[b].prefix
                    || (r.prefix == tab[b].prefix && r.metric < tab[b].metric)
            }
        };
        if take {
            best = Some(i);
        }
    }
    if let Some(b) = best {
        return (0, tab[b].clone());
    }
    let chips = ifaces & 3;
    if chips != 0 && chips & (chips - 1) == 0 {
        let name = if chips == 1 { "w5100" } else { "cogs" };
        let mut o = rt_zero();
        o.iface = chips as u8;
        o.metric = 255;
        o.ifname = name.into();
        return (1, o);
    }
    (-1, rt_zero())
}

fn m_rt_sl0_routes(text: &[u8], n0: usize, max: usize) -> Vec<MRt> {
    let len = text.len();
    let mut i = 0usize;
    // The real `rt_sl0_routes` starts at `n = n0` and returns it unchanged when
    // the table is already at/over `max` (it never truncates the caller's count).
    let mut tab: Vec<MRt> = vec![rt_zero(); n0];
    let (mut ip, mut mask, mut gw) = (0u32, 0u32, 0u32);
    let (mut have_ip, mut have_mask, mut have_gw) = (false, false, false);
    while i < len {
        let mut eol = i;
        while eol < len && text[eol] != b'\n' {
            eol += 1;
        }
        let mut p = i;
        let mut key = Vec::new();
        let mut val = Vec::new();
        let kl = m_rt_tok(text, eol, &mut p, &mut key, 16);
        let vl = if kl > 0 { m_rt_tok(text, eol, &mut p, &mut val, 16) } else { 0 };
        if kl > 0 && vl > 0 {
            if key == b"ip" {
                if let Some(v) = m_ip4_parse(&val) {
                    ip = v;
                    have_ip = true;
                }
            } else if key == b"mask" {
                if let Some(v) = m_ip4_parse(&val) {
                    mask = v;
                    have_mask = true;
                }
            } else if key == b"gw" {
                if let Some(v) = m_ip4_parse(&val) {
                    gw = v;
                    have_gw = true;
                }
            }
        }
        i = eol + 1;
    }
    if tab.len() < max && have_ip && have_mask {
        let pfx = m_rt_prefix_from_mask(mask);
        if pfx >= 0 {
            let mut r = rt_zero();
            r.dst = ip & mask;
            r.mask = mask;
            r.prefix = pfx as u8;
            r.iface = 4;
            r.ifname = "sl0".into();
            tab.push(r);
        }
    }
    if tab.len() < max && have_gw {
        let mut r = rt_zero();
        r.gateway = gw;
        r.iface = 4;
        r.metric = 200;
        r.ifname = "sl0".into();
        tab.push(r);
    }
    tab
}

fn m_rt_ifaces_from_dmesg(text: &[u8]) -> u32 {
    let wtag = b"Driver w5100: W5100 slot ";
    let ctag = b"Driver cogs: CoGS slot ";
    let mut mask: u32 = 0;
    let mut mw = 0usize;
    let mut mc = 0usize;
    for &b in text {
        let c = b & 0x7F;
        if mw == wtag.len() {
            if c >= b'1' && c <= b'7' {
                mask |= 1;
            }
            mw = 0;
        } else if c == wtag[mw] {
            mw += 1;
        } else {
            mw = if c == wtag[0] { 1 } else { 0 };
        }
        if mc == ctag.len() {
            if c >= b'1' && c <= b'7' {
                mask |= 2;
            }
            mc = 0;
        } else if c == ctag[mc] {
            mc += 1;
        } else {
            mc = if c == ctag[0] { 1 } else { 0 };
        }
    }
    mask
}

fn m_rt_u8_dec(v: u32, cap: usize) -> Vec<u8> {
    let mut out = Vec::new();
    if v >= 100 && out.len() + 1 < cap {
        out.push(b'0' + (v / 100) as u8);
    }
    if v >= 10 && out.len() + 1 < cap {
        out.push(b'0' + (v / 10) as u8 % 10);
    }
    if out.len() + 1 < cap {
        out.push(b'0' + (v % 10) as u8);
    }
    out
}

fn m_rt_append(out: &mut Vec<u8>, cap: usize, s: &[u8]) -> Option<usize> {
    if out.len() + s.len() + 1 > cap {
        return None;
    }
    out.extend_from_slice(s);
    Some(out.len())
}

fn m_rt_format_table(tab: &[MRt], ifaces: u32, cap: usize) -> Option<Vec<u8>> {
    let hdr = b"Kernel IP routing table\nDestination     Gateway         Genmask         Flags Metric Iface\n";
    let mut out = Vec::new();
    m_rt_append(&mut out, cap, hdr)?;
    for r in tab {
        if r.iface as u32 & ifaces == 0 {
            continue;
        }
        let d = m_ip4_format(r.dst);
        let g = m_ip4_format(r.gateway);
        let m = m_ip4_format(r.mask);
        let met = m_rt_u8_dec(r.metric as u32, 8);
        m_rt_append(&mut out, cap, d.as_bytes())?;
        m_rt_append(&mut out, cap, b"  ")?;
        m_rt_append(&mut out, cap, g.as_bytes())?;
        m_rt_append(&mut out, cap, b"  ")?;
        m_rt_append(&mut out, cap, m.as_bytes())?;
        m_rt_append(&mut out, cap, if r.gateway != 0 { b"  UG  " } else { b"  U   " })?;
        m_rt_append(&mut out, cap, &met)?;
        m_rt_append(&mut out, cap, b"  ")?;
        m_rt_append(&mut out, cap, r.ifname.as_bytes())?;
        m_rt_append(&mut out, cap, b"\n")?;
    }
    Some(out)
}

fn m_rt_format_get(dst: u32, r: &MRt, cap: usize) -> Option<Vec<u8>> {
    if cap < 16 {
        return None;
    }
    let mut out = m_ip4_format(dst).into_bytes();
    if r.gateway != 0 {
        m_rt_append(&mut out, cap, b" via ")?;
        m_rt_append(&mut out, cap, m_ip4_format(r.gateway).as_bytes())?;
    }
    m_rt_append(&mut out, cap, b" dev ")?;
    m_rt_append(&mut out, cap, r.ifname.as_bytes())?;
    if r.has_src {
        m_rt_append(&mut out, cap, b" src ")?;
        m_rt_append(&mut out, cap, m_ip4_format(r.src).as_bytes())?;
    }
    m_rt_append(&mut out, cap, b" metric ")?;
    m_rt_append(&mut out, cap, &m_rt_u8_dec(r.metric as u32, 8))?;
    m_rt_append(&mut out, cap, b"\n")?;
    Some(out)
}

fn m_rc_lower(c: u8) -> u8 {
    if c.is_ascii_uppercase() {
        c + 32
    } else {
        c
    }
}

fn m_rc_eq_ci(a: &[u8], b: &[u8]) -> bool {
    if a.len() != b.len() {
        return false;
    }
    a.iter().zip(b.iter()).all(|(x, y)| m_rc_lower(*x) == m_rc_lower(*y))
}

fn m_rc_tok(text: &[u8], end: usize, pos: &mut usize, out: &mut Vec<u8>, cap: usize) -> isize {
    let mut i = *pos;
    out.clear();
    while i < end && (text[i] == b' ' || text[i] == b'\t' || text[i] == b'\r') {
        i += 1;
    }
    let mut over = false;
    while i < end && text[i] != b' ' && text[i] != b'\t' && text[i] != b'\r' {
        if out.len() + 1 >= cap {
            over = true;
        } else {
            out.push(text[i]);
        }
        i += 1;
    }
    *pos = i;
    if over {
        -1
    } else {
        out.len() as isize
    }
}

fn m_rc_put(out: &mut Vec<u8>, cap: usize, a: &[u8]) -> bool {
    if a.is_empty() || a.len() >= 64 {
        return false;
    }
    if out.len() + a.len() + 1 > cap {
        return false;
    }
    out.extend_from_slice(a);
    out.push(0);
    true
}

fn m_rc_hosts_lookup(text: &[u8], name: &[u8], cap: usize) -> Vec<Vec<u8>> {
    let len = text.len();
    let mut i = 0usize;
    let mut entries: Vec<Vec<u8>> = Vec::new();
    let mut used = 0usize;
    while i < len {
        let mut eol = i;
        while eol < len && text[eol] != b'\n' {
            eol += 1;
        }
        let mut p = i;
        let mut tok = Vec::new();
        let tl = m_rc_tok(text, eol, &mut p, &mut tok, 64);
        if tl > 0 && tok[0] != b'#' {
            let addr = tok.clone();
            let alen = tl as usize;
            let mut matched = false;
            loop {
                let tl2 = m_rc_tok(text, eol, &mut p, &mut tok, 64);
                if tl2 == 0 {
                    break;
                }
                if tl2 < 0 {
                    continue;
                }
                if tok[0] == b'#' {
                    break;
                }
                if m_rc_eq_ci(&tok, name) {
                    matched = true;
                }
            }
            if matched && entries.len() < 8 && alen != 0 && alen < 64 && used + alen + 1 <= cap {
                entries.push(String::from_utf8_lossy(&addr).into_owned().into_bytes());
                used += alen + 1;
            }
        }
        i = eol + 1;
    }
    entries
}

fn m_rc_resolv_parse(text: &[u8]) -> (bool, u32, Vec<Vec<u8>>) {
    let len = text.len();
    let mut i = 0usize;
    let mut has_ns = false;
    let mut ns = 0u32;
    let mut search: Vec<Vec<u8>> = Vec::new();
    while i < len {
        let mut eol = i;
        while eol < len && text[eol] != b'\n' {
            eol += 1;
        }
        let mut p = i;
        let mut key = Vec::new();
        if m_rc_tok(text, eol, &mut p, &mut key, 16) > 0 && key[0] != b'#' {
            if key == b"nameserver" {
                let mut v = Vec::new();
                if !has_ns && m_rc_tok(text, eol, &mut p, &mut v, 16) > 0 {
                    if let Some(a) = m_ip4_parse(&v) {
                        ns = a;
                        has_ns = true;
                    }
                }
            } else if key == b"search" {
                loop {
                    let mut d = Vec::new();
                    let tl = m_rc_tok(text, eol, &mut p, &mut d, 48);
                    if tl == 0 {
                        break;
                    }
                    if tl > 0 && search.len() < 4 {
                        search.push(d.clone());
                    }
                }
            }
        }
        i = eol + 1;
    }
    (has_ns, ns, search)
}

fn m_rc_copy_str(s: &[u8], cap: usize) -> Option<Vec<u8>> {
    if s.len() + 1 > cap {
        None
    } else {
        Some(s.to_vec())
    }
}

fn m_rc_candidate(name: &[u8], search: &[Vec<u8>], i: usize, cap: usize) -> Option<Vec<u8>> {
    if name.contains(&b'.') || search.is_empty() {
        return if i == 0 { m_rc_copy_str(name, cap) } else { None };
    }
    if i < search.len() {
        if name.len() + search[i].len() + 2 > cap {
            return None;
        }
        let mut v = name.to_vec();
        v.push(b'.');
        v.extend_from_slice(&search[i]);
        return Some(v);
    }
    if i == search.len() {
        m_rc_copy_str(name, cap)
    } else {
        None
    }
}

fn m_rc_candidates(name: &[u8], search: &[Vec<u8>]) -> usize {
    if name.contains(&b'.') || search.is_empty() {
        1
    } else {
        search.len() + 1
    }
}

fn m_dns_encode_name(name: &[u8], cap: usize) -> Option<Vec<u8>> {
    if name.is_empty() || name[0] == b'.' {
        return None;
    }
    let mut out = Vec::new();
    let mut rest = name;
    let mut total = 0usize;
    loop {
        let dot = rest.iter().position(|&c| c == b'.');
        let len = dot.unwrap_or(rest.len());
        if len == 0 || len > 63 {
            return None;
        }
        if out.len() + 1 + len > cap {
            return None;
        }
        out.push(len as u8);
        out.extend_from_slice(&rest[..len]);
        total += len + 1;
        if total > 253 {
            return None;
        }
        match dot {
            None => break,
            Some(d) => {
                rest = &rest[d + 1..];
                if rest.is_empty() {
                    return None;
                }
            }
        }
    }
    if out.len() + 1 > cap {
        return None;
    }
    out.push(0);
    Some(out)
}

fn m_dns_build_query(name: &[u8], id: u32, cap: usize) -> Option<Vec<u8>> {
    if cap < 12 + 4 + 4 {
        return None;
    }
    let mut out = vec![0u8; 12];
    out[0] = (id >> 8) as u8;
    out[1] = id as u8;
    out[2] = 0x01;
    out[5] = 1;
    let q = m_dns_encode_name(name, cap - 12)?;
    if out.len() + q.len() + 4 > cap {
        return None;
    }
    out.extend_from_slice(&q);
    out.extend_from_slice(&[0, 1, 0, 1]);
    Some(out)
}

fn m_rc_dns_build_a(name: &[u8], id: u32, cap: usize) -> Option<Vec<u8>> {
    if name.is_empty() || name[0] == b'.' || cap < 16 {
        return None;
    }
    let mut out = vec![0u8; 12];
    out[0] = (id >> 8) as u8;
    out[1] = id as u8;
    out[2] = 0x01;
    out[5] = 1;
    let mut p = 0usize;
    let mut total = 0usize;
    while p < name.len() {
        let mut dot = p;
        while dot < name.len() && name[dot] != b'.' {
            dot += 1;
        }
        let len = dot - p;
        if len == 0 || len > 63 || out.len() + 1 + len + 5 > cap || total + len + 1 > 253 {
            return None;
        }
        out.push(len as u8);
        out.extend_from_slice(&name[p..dot]);
        total += len + 1;
        p = dot;
        if p < name.len() && name[p] == b'.' {
            p += 1;
            if p >= name.len() {
                return None;
            }
        }
    }
    out.extend_from_slice(&[0, 0, 1, 0, 1]);
    Some(out)
}

fn m_dns_read_name(p: &[u8], mut off: usize, cap: usize) -> Option<(Vec<u8>, usize)> {
    if cap < 2 {
        return None;
    }
    let mut hops = 0usize;
    let mut used = 0usize;
    let mut out = Vec::new();
    let mut done = false;
    let mut first_next: Option<usize> = None;
    while !done {
        if off >= p.len() {
            return None;
        }
        let l = p[off];
        if l & 0xC0 == 0xC0 {
            if off + 1 >= p.len() {
                return None;
            }
            let ptr = (((l & 0x3F) as usize) << 8) | p[off + 1] as usize;
            if first_next.is_none() {
                first_next = Some(off + 2);
            }
            hops += 1;
            if hops > 16 {
                return None;
            }
            if ptr >= p.len() || ptr == off {
                return None;
            }
            off = ptr;
            continue;
        }
        if l & 0xC0 != 0 {
            return None;
        }
        off += 1;
        if l == 0 {
            done = true;
            break;
        }
        let l = l as usize;
        if off + l > p.len() {
            return None;
        }
        if used > 0 && used < cap {
            out.push(b'.');
            used += 1;
        }
        if used + l >= cap {
            return None;
        }
        out.extend_from_slice(&p[off..off + l]);
        used += l;
        off += l;
    }
    let next = first_next.unwrap_or(off);
    Some((out, next))
}

fn m_rc_dns_first_a(pkt: &[u8], id: u32, qname: &[u8]) -> Option<u32> {
    if pkt.len() < 12 {
        return None;
    }
    if (((pkt[0] as u32) << 8) | pkt[1] as u32) != id {
        return None;
    }
    if pkt[2] & 0x80 == 0 || pkt[2] & 0x02 != 0 {
        return None;
    }
    if pkt[3] & 0x0F != 0 {
        return None;
    }
    let qd = ((pkt[4] as usize) << 8) | pkt[5] as usize;
    let an = ((pkt[6] as usize) << 8) | pkt[7] as usize;
    if qd < 1 {
        return None;
    }
    let mut off = 12usize;
    for i in 0..qd {
        let (name, next) = m_dns_read_name(pkt, off, 128)?;
        if i == 0 && !m_rc_eq_ci(&name, qname) {
            return None;
        }
        off = next + 4;
        if off > pkt.len() {
            return None;
        }
    }
    for _ in 0..an {
        let (_name, next) = m_dns_read_name(pkt, off, 128)?;
        off = next;
        if off + 10 > pkt.len() {
            return None;
        }
        let typ = ((pkt[off] as u32) << 8) | pkt[off + 1] as u32;
        let rrlen = ((pkt[off + 8] as usize) << 8) | pkt[off + 9] as usize;
        off += 10;
        if off + rrlen > pkt.len() {
            return None;
        }
        if typ == 1 && rrlen == 4 {
            return Some(
                ((pkt[off] as u32) << 24)
                    | ((pkt[off + 1] as u32) << 16)
                    | ((pkt[off + 2] as u32) << 8)
                    | pkt[off + 3] as u32,
            );
        }
        off += rrlen;
    }
    None
}

// ---- transcript protocol ----

fn hx(b: &[u8]) -> String {
    hexbytes(b)
}

fn input_line(inp: &MrrInput) -> String {
    match inp.kind {
        0 => format!("P {} {}", inp.a, hx(&inp.text)),
        1 => format!("L {} {:08x} {} {}", inp.a, inp.b, inp.c, hx(&inp.text)),
        2 => format!("T {} {} {}", inp.a, inp.b, hx(&inp.text)),
        3 => format!("G {:08x} {} {} {}", inp.a, inp.b, inp.c, hx(&inp.text)),
        4 => format!("S {} {} {}", inp.a, inp.b, hx(&inp.text)),
        5 => format!("D {}", hx(&inp.text)),
        6 => format!("H {} {} {}", inp.a, hx(&inp.name), hx(&inp.text)),
        7 => format!("R {}", hx(&inp.text)),
        8 => format!("C {} {} {} {}", inp.a, inp.b, hx(&inp.name), hx(&inp.text)),
        9 => format!("B {} {:04x} {}", inp.b, inp.a, hx(&inp.name)),
        10 => format!("E {} {:04x} {}", inp.b, inp.a, hx(&inp.name)),
        11 => format!("Q {:04x} {} {}", inp.a, hx(&inp.name), hx(&inp.text)),
        _ => String::new(),
    }
}

fn route_fields(i: usize, r: &MRt) -> String {
    format!(
        "{i} {:08x} {:08x} {:08x} {:08x} {} {} {} {} {}",
        r.dst, r.mask, r.gateway, r.src, r.prefix, r.iface, r.metric, r.has_src as u8, r.ifname
    )
}

fn route_line(prefix: &str, i: usize, r: &MRt) -> String {
    format!("{prefix} {}", route_fields(i, r))
}

fn expected(inp: &MrrInput) -> Vec<String> {
    let mut lines = Vec::new();
    match inp.kind {
        0 => {
            let tab = m_rt_parse(&inp.text, inp.a as usize);
            lines.push(format!("P {}", tab.len()));
            for (i, r) in tab.iter().enumerate() {
                lines.push(route_line("P", i, r));
            }
        }
        1 => {
            let tab = m_rt_parse(&inp.text, inp.c as usize);
            let (rc, r) = m_rt_lookup(&tab, inp.a, inp.b);
            if rc < 0 {
                lines.push("L -1".into());
            } else {
                lines.push(format!(
                    "L {rc} {:08x} {:08x} {:08x} {:08x} {} {} {} {} {}",
                    r.dst, r.mask, r.gateway, r.src, r.prefix, r.iface, r.metric, r.has_src as u8, r.ifname
                ));
            }
        }
        2 => {
            let tab = m_rt_parse(&inp.text, RT_MAX);
            let cap = (inp.b as usize).min(1024);
            match m_rt_format_table(&tab, inp.a, cap) {
                Some(o) => lines.push(format!("T {} {}", o.len(), hx(&o))),
                None => lines.push("T -1 -".into()),
            }
        }
        3 => {
            let tab = m_rt_parse(&inp.text, RT_MAX);
            let cap = (inp.c as usize).min(1024);
            let (rc, r) = m_rt_lookup(&tab, inp.b, inp.a);
            if rc < 0 {
                lines.push("G NA".into());
            } else {
                match m_rt_format_get(inp.a, &r, cap) {
                    Some(o) => lines.push(format!("G {} {}", o.len(), hx(&o))),
                    None => lines.push("G -1 -".into()),
                }
            }
        }
        4 => {
            let tab = m_rt_sl0_routes(
                &inp.text,
                (inp.a as usize).min(RT_MAX),
                (inp.b as usize).min(RT_MAX),
            );
            lines.push(format!("S {}", tab.len()));
            for (i, r) in tab.iter().enumerate() {
                lines.push(route_line("S", i, r));
            }
        }
        5 => lines.push(format!("D {}", m_rt_ifaces_from_dmesg(&inp.text))),
        6 => {
            let cap = (inp.a as usize).min(1024);
            let entries = m_rc_hosts_lookup(&inp.text, &inp.name, cap);
            lines.push(format!("H {}", entries.len()));
            for (i, e) in entries.iter().enumerate() {
                lines.push(format!("H {} {}", i, String::from_utf8_lossy(e)));
            }
        }
        7 => {
            let (has_ns, ns, search) = m_rc_resolv_parse(&inp.text);
            lines.push(format!("R {} {:08x} {}", has_ns as u8, if has_ns { ns } else { 0 }, search.len()));
            for (i, s) in search.iter().enumerate() {
                lines.push(format!("R {} {}", i, String::from_utf8_lossy(s)));
            }
        }
        8 => {
            let (_has, _ns, search) = m_rc_resolv_parse(&inp.text);
            let cap = (inp.b as usize).min(2048);
            let ncand = m_rc_candidates(&inp.name, &search);
            match m_rc_candidate(&inp.name, &search, inp.a as usize, cap) {
                Some(v) => lines.push(format!("C {} {} {}", ncand, v.len(), hx(&v))),
                None => lines.push(format!("C {ncand} -1 -")),
            }
        }
        9 => {
            let cap = (inp.b as usize).min(2048);
            match m_rc_dns_build_a(&inp.name, inp.a, cap) {
                Some(v) => lines.push(format!("B {} {}", v.len(), hx(&v))),
                None => lines.push("B -1 -".into()),
            }
        }
        10 => {
            let cap = (inp.b as usize).min(2048);
            let q = m_dns_build_query(&inp.name, inp.a, cap);
            let r = m_rc_dns_build_a(&inp.name, inp.a, cap);
            let eq = q.is_some() && q == r;
            let hex = r.as_ref().map(|v| hx(v)).unwrap_or_else(|| "-".into());
            lines.push(format!(
                "E {} {} {} {}",
                q.as_ref().map(|v| v.len() as i64).unwrap_or(-1),
                r.as_ref().map(|v| v.len() as i64).unwrap_or(-1),
                eq as u8,
                hex
            ));
        }
        11 => match m_rc_dns_first_a(&inp.text, inp.a, &inp.name) {
            Some(a) => lines.push(format!("Q 0 {:08x}", a)),
            None => lines.push("Q -1 00000000".into()),
        },
        _ => {}
    }
    lines
}

const RT_MAX: usize = 32;

// ---- run ----

#[derive(Clone, Debug, Serialize)]
pub struct MrrRun {
    pub passed: bool,
    pub failure_signature: Option<String>,
    pub transcript_sha: String,
}

fn fnv32(bytes: &[u8]) -> u32 {
    let mut h: u32 = 0x811c9dc5;
    for &b in bytes {
        h ^= b as u32;
        h = h.wrapping_mul(0x01000193);
    }
    h
}

fn run_case(case: &MrrCase, mode: MrrMut) -> Result<MrrRun, String> {
    let exe_path = exe(mode)?;
    let mut input = String::new();
    let mut groups: Vec<u8> = Vec::new();
    for inp in &case.inputs {
        input.push_str(&input_line(inp));
        input.push('\n');
    }
    let sp = std::process::id() as u64 * 1_000_000 + {
        static CTR: AtomicU64 = AtomicU64::new(0);
        CTR.fetch_add(1, Ordering::Relaxed)
    };
    let in_path = crate::tmp::track_path(std::env::temp_dir().join(format!("a2-ephyra-mrr-{sp}.in")));
    std::fs::write(&in_path, &input).map_err(|e| e.to_string())?;
    let fin = std::fs::File::open(&in_path).map_err(|e| e.to_string())?;
    let out = Command::new(exe_path)
        .stdin(Stdio::from(fin))
        .output()
        .map_err(|e| format!("spawn driver: {e}"))?;
    let _ = std::fs::remove_file(&in_path);
    if !out.status.success() {
        return Ok(MrrRun {
            passed: false,
            failure_signature: Some("mrr:driver_crash".into()),
            transcript_sha: String::new(),
        });
    }
    let stdout = String::from_utf8_lossy(&out.stdout);
    let actual: Vec<&str> = stdout.lines().collect();
    let mut all_expected: Vec<String> = Vec::new();
    for inp in &case.inputs {
        let el = expected(inp);
        for _ in 0..el.len() {
            groups.push(inp.kind);
        }
        all_expected.extend(el);
    }
    let mut failure: Option<String> = None;
    if actual.len() != all_expected.len() {
        if std::env::var_os("A2_MRR_DEBUG").is_some() {
            eprintln!("MRR LEN actual={} expected={}", actual.len(), all_expected.len());
            for (i, l) in actual.iter().enumerate() {
                eprintln!("A[{i}] {l:?}");
            }
            for (i, l) in all_expected.iter().enumerate() {
                eprintln!("E[{i}] {l:?}");
            }
        }
        failure = Some(format!("mrr:len"));
    } else {
        for i in 0..all_expected.len() {
            if actual[i] != all_expected[i] {
                let kind = groups.get(i).copied().unwrap_or(255);
                failure = Some(format!("mrr:{kind}"));
                if std::env::var_os("A2_MRR_DEBUG").is_some() {
                    eprintln!("MRR MISMATCH line {i}: expected {:?} actual {:?}", all_expected[i], actual[i]);
                }
                break;
            }
        }
    }
    let sha = format!("{:08x}", fnv32(out.stdout.as_slice()));
    Ok(MrrRun { passed: failure.is_none(), failure_signature: failure, transcript_sha: sha })
}

pub fn run_mrr(case: &MrrCase, mode: MrrMut) -> Result<MrrRun, String> {
    run_case(case, mode)
}

pub fn run_mrr_clean(case: &MrrCase, _mutate: bool) -> Result<MrrRun, String> {
    run_case(case, MrrMut::Clean)
}

pub fn mrr_witness_case() -> MrrCase {
    MrrCase { inputs: crate::case::mrr_witness_inputs() }
}

pub const MRR_MAX: usize = crate::case::MRR_MAX_INPUTS;

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn clean_witness_passes() {
        let case = mrr_witness_case();
        assert!(case.in_support());
        let r = run_mrr(&case, MrrMut::Clean).expect("run");
        assert!(r.passed, "clean witness failed: {:?}", r.failure_signature);
    }

    #[test]
    fn mutations_kill_with_distinct_signatures() {
        let case = mrr_witness_case();
        let mut sigs = std::collections::BTreeSet::new();
        for m in MRR_MUTATIONS {
            let r = run_mrr(&case, m).expect("run mutant");
            assert!(!r.passed, "mutation {m:?} survived");
            sigs.insert(r.failure_signature.expect("signature"));
        }
        assert!(sigs.len() >= 6, "distinct signatures: {sigs:?}");
    }
}

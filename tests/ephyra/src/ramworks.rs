//! RamWorks bank-layout slice (A2-1121, ROCK-P2; backs P5.2).
//!
//! Deterministic model of the P5.2 A2K v3 **top-relative** placement,
//! transcribed from the A2-1108 tree (`040cd21`, tip `83be2fb`):
//!
//! * `os/maux/a2boot/a2boot.h`: `A2K_VFS_BANK(banks) = banks-1`,
//!   `A2K_TMPFS_BANK(banks) = banks-3` when `banks >= A2K_TMPFS_BANKS`
//!   (8) else the disabled sentinel (`0` at `040cd21`, fixed to `$FF`
//!   `A2K_TMPFS_NONE` by A2-1122 -- never a P1 vector index),
//!   `A2K_PARK_BANK(banks) = banks-2`, `A2K_MIN_BANKS = 4`, and the
//!   main-ZP placement plane `$52` (live bulk bank), `$53` (tmpfs),
//!   `$54` (VFS).
//! * `os/maux/direct/kernel/0024-A2-1108-top-of-ram-bank-placement.patch`:
//!   `PRC_BANKPROBE` skips bank 0 (annex), bank 1 (pid 1), the tmpfs
//!   (`$53`) and the VFS (`$54`); the free list is the remaining banks
//!   below the VFS, capped at `PBP_FLCAP` (46 = PCB_COUNT-2), with the
//!   overflow offered to the pool.
//! * `scripts/check-a21122-banks.py`: N=4 publishes the plane `3/$FF/3`
//!   (the live bulk bank starts at the VFS), N=7 has no tmpfs, N=8 does,
//!   and N<4 is refused by the loader (`MX_EBADK`).
//!
//! The mutation is the pre-P5.2 placement: hard-coded VFS bank 59
//! (`$3B`) and tmpfs bank 58 (`$3A`) regardless of `N`, which on any
//! `<64`-bank machine is out of range (or, at 64 banks, leaves banks
//! above the VFS in the free list) -- the collision P5.2 removed.

use crate::case::RamworksCase;
use serde::{Deserialize, Serialize};

pub const A2K_VERSION: u8 = 3;
pub const A2K_MIN_BANKS: u16 = 4;
pub const A2K_TMPFS_BANKS: u16 = 8;
pub const A2K_TMPFS_NONE: u16 = 0xFF;
pub const A2K_ZP_CUR: u8 = 0x52;
pub const A2K_ZP_TMPFS: u8 = 0x53;
pub const A2K_ZP_VFS: u8 = 0x54;
/// `PBP_FLCAP equ 46` (`PCB_COUNT-2`) in the kernel's `process.s`.
pub const FREE_LIST_CAP: usize = 46;
/// The pre-P5.2 hard-coded placement the mutation reproduces.
pub const VFS_BANK_HARD: u16 = 0x3B; // 59
pub const TMPFS_BANK_HARD: u16 = 0x3A; // 58

#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct Layout {
    pub banks: u16,
    pub tmpfs_build: bool,
    pub annex: u16,
    pub pid1: u16,
    pub park: u16,
    pub vfs: u16,
    pub tmpfs: Option<u16>,
    pub cur: u16,
    pub free_list: Vec<u16>,
    pub pool: Vec<u16>,
}

impl Layout {
    /// Every bank named by the placement, with its role, for disjointness
    /// and range checks. `park` is transient (the main segments leave it
    /// before the jump) so it is not part of the partition.
    pub fn roles(&self) -> Vec<(&'static str, u16)> {
        // `cur` is the live-bulk alias of the VFS at load (the plane
        // checks it separately); only reservations belong here.
        let mut v = vec![("annex", self.annex), ("pid1", self.pid1), ("park", self.park), ("vfs", self.vfs)];
        if let Some(t) = self.tmpfs {
            v.push(("tmpfs", t));
        }
        v
    }

    /// Partition buckets that must cover `0..N` exactly once.
    pub fn partition(&self) -> Vec<(&'static str, u16)> {
        let mut v = vec![("annex", self.annex), ("pid1", self.pid1), ("vfs", self.vfs)];
        if let Some(t) = self.tmpfs {
            v.push(("tmpfs", t));
        }
        v.extend(self.free_list.iter().map(|b| ("free", *b)));
        v.extend(self.pool.iter().map(|b| ("pool", *b)));
        v
    }
}

/// The A2K v3 placement for a probed bank count. `prefix = true` is the
/// pre-P5.2 hard-coded placement (the mutation control).
pub fn layout(case: &RamworksCase, prefix: bool) -> Layout {
    let n = case.banks;
    let (vfs, tmpfs) = if prefix {
        (
            VFS_BANK_HARD,
            if case.tmpfs_build { Some(TMPFS_BANK_HARD) } else { None },
        )
    } else {
        (
            n - 1,
            if case.tmpfs_build && n >= A2K_TMPFS_BANKS {
                Some(n - 3)
            } else {
                None
            },
        )
    };
    let park = n.wrapping_sub(2);
    let mut free_list = Vec::new();
    let mut pool = Vec::new();
    for b in 2..n {
        if b == vfs || Some(b) == tmpfs {
            continue;
        }
        if free_list.len() < FREE_LIST_CAP {
            free_list.push(b);
        } else {
            pool.push(b);
        }
    }
    Layout {
        banks: n,
        tmpfs_build: case.tmpfs_build,
        annex: 0,
        pid1: 1,
        park,
        vfs,
        tmpfs,
        cur: vfs,
        free_list,
        pool,
    }
}

#[derive(Clone, Debug, Default, Serialize, Deserialize)]
pub struct RamworksChecks {
    /// The loader's `A2K_MIN_BANKS` floor.
    pub min_banks: bool,
    /// Every named bank is a real bank (`< N`).
    pub in_range: bool,
    /// No bank carries two roles (park excepted: transient).
    pub disjoint: bool,
    /// The partition covers every bank in `0..N` exactly once.
    pub conservation: bool,
    /// The VFS is the top bank (`N-1`).
    pub vfs_top: bool,
    /// The tmpfs is `N-3` iff the build has one and `N >= 8`.
    pub tmpfs_rule: bool,
    /// The free list never exceeds `PBP_FLCAP`.
    pub free_cap: bool,
    /// The `$52-$54` plane: live bank at the VFS, sentinel for no tmpfs.
    pub plane: bool,
}

#[derive(Clone, Debug, Serialize, Deserialize)]
pub struct RamworksResult {
    pub passed: bool,
    pub failure_signature: Option<String>,
    pub checks: RamworksChecks,
    pub vfs: u16,
    pub tmpfs: Option<u16>,
    pub park: u16,
    pub free_len: usize,
    pub pool_len: usize,
    /// Two identical runs of the same placement.
    pub replay_identical: bool,
}

pub fn run_ramworks(case: &RamworksCase, mutate: bool) -> Result<RamworksResult, String> {
    if !case.in_support() {
        return Err("ramworks case out of support".into());
    }
    let l = layout(case, mutate);
    let l2 = layout(case, mutate);
    let roles = l.roles();
    let in_range = roles.iter().all(|(_, b)| *b < l.banks)
        && l.free_list.iter().all(|b| *b < l.banks)
        && l.pool.iter().all(|b| *b < l.banks);
    let mut seen = std::collections::BTreeSet::new();
    let disjoint = roles.iter().all(|(_, b)| seen.insert(*b));
    let part = l.partition();
    let mut pseen = std::collections::BTreeSet::new();
    let conservation = part.len() == l.banks as usize
        && part.iter().all(|(_, b)| pseen.insert(*b))
        && pseen.iter().copied().eq(0..l.banks);
    let checks = RamworksChecks {
        min_banks: l.banks >= A2K_MIN_BANKS,
        in_range,
        disjoint,
        conservation,
        vfs_top: l.vfs == l.banks - 1,
        tmpfs_rule: l.tmpfs
            == if case.tmpfs_build && l.banks >= A2K_TMPFS_BANKS {
                Some(l.banks - 3)
            } else {
                None
            },
        free_cap: l.free_list.len() <= FREE_LIST_CAP,
        plane: l.cur == l.vfs
            && l.park == l.banks.wrapping_sub(2)
            && (A2K_ZP_CUR, A2K_ZP_TMPFS, A2K_ZP_VFS) == (0x52, 0x53, 0x54)
            && l.tmpfs != Some(A2K_TMPFS_NONE),
    };
    let order: [(&'static str, bool); 8] = [
        ("in_range", checks.in_range),
        ("disjoint", checks.disjoint),
        ("conservation", checks.conservation),
        ("vfs_top", checks.vfs_top),
        ("tmpfs_rule", checks.tmpfs_rule),
        ("free_cap", checks.free_cap),
        ("plane", checks.plane),
        ("min_banks", checks.min_banks),
    ];
    let sig = order
        .iter()
        .find(|(_, ok)| !*ok)
        .map(|(n, _)| format!("ramworks:{n}"));
    Ok(RamworksResult {
        passed: sig.is_none(),
        failure_signature: sig,
        checks,
        vfs: l.vfs,
        tmpfs: l.tmpfs,
        park: l.park,
        free_len: l.free_list.len(),
        pool_len: l.pool.len(),
        replay_identical: l == l2,
    })
}

//! ROCK-P1a adapter: isolated Ephyra workspace driving the deterministic
//! `a2emu65` simulator over COPYIN/COPYOUT + LSEG2/LC-bank ABI cases.
//! HOST-only and opt-in: nothing here is referenced by default lab gates,
//! and no guest artifact is ever an output (plan §3.1).

pub mod a2minix_populate;
pub mod b1c;
pub mod bc_zpage;
pub mod bank1;
pub mod campaign;
pub mod chime_ay;
pub mod comp;
pub mod case;
pub mod diff;
pub mod doas;
pub mod driver;
pub mod guest;
pub mod kstat;
pub mod kstat_mask;
pub mod msh_redir;
pub mod oracle;
pub mod nfscp;
pub mod nfscp_xdr;
pub mod perf;
pub mod prodoscp_fatcp;
pub mod ssc;
pub mod sha256;
pub mod net;
pub mod proc;
pub mod pkg;
pub mod ramworks;
pub mod runlevel;
pub mod sched;
pub mod ticket;
pub mod vfs;
pub mod waitcore;
pub mod httpd_guestbook;
pub mod dmf;
pub mod fd_bitmap;
pub mod dirty_cycle;
pub mod a2boot_select;
pub mod svc_inetd_auto;
pub mod cb_pool_geom;
pub mod getty_service_irq;
pub mod a2xterm_cr_font;
pub mod lsslot_via_probe;
pub mod ping_telnet_guard;
pub mod ed_dirty_write;
pub mod getty_ssc_irq;
pub mod tmpfs_dispatch_ops;
pub mod telnet_iac_codec;
pub mod zx02;
pub mod inetd_conf_parse;
pub mod rc_conf_parse;
pub mod httpd_core_parse;
pub mod telnet_iac_proto;
pub mod pwdb_pwhash;
pub mod spflash_core;
